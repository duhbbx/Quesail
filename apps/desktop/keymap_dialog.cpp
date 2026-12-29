#include "keymap_dialog.hpp"
#include "quesail/i18n.hpp"

#include "components.hpp"
#include "search_highlights.hpp"
#include "export_paths.hpp"
#include "message_dialog.hpp"

#include <QAbstractTableModel>
#include <QColor>
#include <QFile>
#include <QFileDialog>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QKeySequence>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QSaveFile>
#include <QSet>
#include <QSignalBlocker>
#include <QSortFilterProxyModel>
#include <QStyledItemDelegate>
#include <QTableView>
#include <QVBoxLayout>
#include <utility>

namespace {

constexpr qint64 kMaxKeymapJsonBytes = 2 * 1024 * 1024;

void applyConflictBadge(QLabel *badge, int conflictCount) {
    if (!badge)
        return;
    const auto p = quesail::ui::themePalette(quesail::ui::currentThemeMode());
    const bool hasConflict = conflictCount > 0;
    const QString bg = hasConflict ? p.badgeProdBg : p.badgeDevBg;
    const QString fg = hasConflict ? p.badgeProdFg : p.badgeDevFg;
    badge->setText(hasConflict ? quesail::trText(QStringLiteral("存在 %1 处快捷键冲突")).arg(conflictCount)
                               : QStringLiteral("无快捷键冲突"));
    badge->setStyleSheet(QStringLiteral("QLabel { background:%1; color:%2; border:1px solid %2; "
                                        "border-radius:9px; padding:1px 8px; font-size:11px; font-weight:600; }")
                             .arg(bg, fg));
}

} // namespace

class KeymapDialog::BindingsModel final : public QAbstractTableModel {
public:
    explicit BindingsModel(quesail::KeymapProfile *profile, QObject *parent = nullptr)
        : QAbstractTableModel(parent), profile_(profile) {}

    void reload() {
        beginResetModel();
        recomputeConflicts();
        endResetModel();
    }

    void refreshConflicts() {
        recomputeConflicts();
        if (rowCount() > 0)
            emit dataChanged(index(0, 0), index(rowCount() - 1, columnCount() - 1));
    }

    int rowCount(const QModelIndex &parent = QModelIndex()) const override {
        return (parent.isValid() || !profile_) ? 0 : profile_->bindings.size();
    }

    int columnCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : 4;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case 0: return quesail::trText(QStringLiteral("分类"));
        case 1: return quesail::trText(QStringLiteral("操作名称"));
        case 2: return quesail::trText(QStringLiteral("命令标识"));
        case 3: return quesail::trText(QStringLiteral("快捷键"));
        default: return {};
        }
    }

    Qt::ItemFlags flags(const QModelIndex &index) const override {
        if (!index.isValid())
            return Qt::NoItemFlags;
        auto base = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
        if (index.column() == 3)
            base |= Qt::ItemIsEditable;
        return base;
    }

    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override {
        if (!profile_ || !index.isValid() || index.row() < 0 || index.row() >= profile_->bindings.size())
            return {};
        const auto &b = profile_->bindings.at(index.row());
        const bool conflicted = conflictingActionIds_.contains(b.actionId);
        const auto p = quesail::ui::themePalette(quesail::ui::currentThemeMode());

        if (role == Qt::DisplayRole) {
            switch (index.column()) {
            case 0: return b.category;
            case 1: return b.actionLabel;
            case 2: return b.actionId;
            case 3: return b.sequence.isEmpty() ? QStringLiteral("未绑定") : b.sequence;
            default: return {};
            }
        }
        if (role == Qt::EditRole && index.column() == 3)
            return b.sequence;
        if (role == Qt::FontRole && (index.column() == 2 || index.column() == 3))
            return QFontDatabase::systemFont(QFontDatabase::FixedFont);
        if (role == Qt::ForegroundRole) {
            if (conflicted && index.column() == 3)
                return QColor(p.danger);
            if (index.column() == 3 && b.sequence.isEmpty())
                return QColor(p.textMuted);
        }
        if (role == Qt::BackgroundRole && conflicted)
            return QColor(p.badgeProdBg);
        if (role == Qt::ToolTipRole && conflicted)
            return QStringLiteral("该快捷键与其他操作冲突，请修改或清空");
        return {};
    }

    bool setData(const QModelIndex &index, const QVariant &value, int role = Qt::EditRole) override {
        if (!profile_ || !index.isValid() || index.column() != 3 || role != Qt::EditRole)
            return false;
        const int row = index.row();
        if (row < 0 || row >= profile_->bindings.size())
            return false;

        const QString nextSeq = value.toString().trimmed();
        if (profile_->bindings.at(row).sequence == nextSeq)
            return false;

        profile_->bindings[row].sequence = nextSeq;
        recomputeConflicts();
        emit dataChanged(this->index(0, 0), this->index(rowCount() - 1, columnCount() - 1));
        if (onEdited)
            onEdited();
        return true;
    }

    std::function<void()> onEdited;

private:
    void recomputeConflicts() {
        conflictingActionIds_.clear();
        if (!profile_)
            return;
        const auto conflicts = quesail::findShortcutConflicts(*profile_);
        for (const auto &pair : conflicts) {
            for (const QString &actionId : pair.second)
                conflictingActionIds_.insert(actionId);
        }
    }

    quesail::KeymapProfile *profile_ = nullptr;
    QSet<QString> conflictingActionIds_;
};

class KeymapDialog::ShortcutDelegate final : public QStyledItemDelegate {
public:
    explicit ShortcutDelegate(QObject *parent = nullptr) : QStyledItemDelegate(parent) {}

    QWidget *createEditor(QWidget *parent, const QStyleOptionViewItem &, const QModelIndex &) const override {
        auto *editor = new QKeySequenceEdit(parent);
        connect(editor, &QKeySequenceEdit::editingFinished, this, [this, editor] {
            auto *self = const_cast<ShortcutDelegate *>(this);
            emit self->commitData(editor);
            emit self->closeEditor(editor, QAbstractItemDelegate::NoHint);
        });
        return editor;
    }

    void setEditorData(QWidget *editor, const QModelIndex &index) const override {
        auto *seqEdit = qobject_cast<QKeySequenceEdit *>(editor);
        if (!seqEdit)
            return;
        const QString seqStr = index.data(Qt::EditRole).toString();
        seqEdit->setKeySequence(QKeySequence::fromString(seqStr, QKeySequence::PortableText));
    }

    void setModelData(QWidget *editor, QAbstractItemModel *model, const QModelIndex &index) const override {
        auto *seqEdit = qobject_cast<QKeySequenceEdit *>(editor);
        if (!seqEdit || !model)
            return;
        const QString text = seqEdit->keySequence().toString(QKeySequence::PortableText);
        model->setData(index, text, Qt::EditRole);
    }

    void updateEditorGeometry(QWidget *editor, const QStyleOptionViewItem &option,
                              const QModelIndex &) const override {
        if (editor)
            editor->setGeometry(option.rect);
    }
};

KeymapDialog::KeymapDialog(const quesail::KeymapProfile &initial, QWidget *parent)
    : QDialog(parent), profile_(initial) {
    if (profile_.bindings.isEmpty())
        profile_ = quesail::builtinKeymapProfile(profile_.preset);

    setWindowTitle(QStringLiteral("快捷键方案设置"));
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    resize(780, 540);
    setMinimumSize(660, 440);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(16, 14, 16, 14);
    root->setSpacing(10);

    // Top controls row
    auto *topRow = new QHBoxLayout;
    topRow->setSpacing(8);

    auto *presetLabel = new QLabel(QStringLiteral("预设方案"), this);
    presetSelect_ = new quesail::ui::Select(this);
    for (const auto preset : {quesail::KeymapPreset::Default, quesail::KeymapPreset::DataGrip,
                              quesail::KeymapPreset::VSCode, quesail::KeymapPreset::Navicat,
                              quesail::KeymapPreset::Emacs, quesail::KeymapPreset::DBeaver,
                              quesail::KeymapPreset::Custom}) {
        presetSelect_->addItem(quesail::keymapPresetLabel(preset), static_cast<int>(preset));
    }
    presetSelect_->setMinimumWidth(150);

    filterInput_ = new quesail::ui::TextInput(this);
    filterInput_->setPlaceholderText(QStringLiteral("筛选分类、操作名称或快捷键"));
    filterInput_->setClearButtonEnabled(true);

    conflictBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("无快捷键冲突"), QStringLiteral("success"), this);

    topRow->addWidget(presetLabel);
    topRow->addWidget(presetSelect_);
    topRow->addWidget(filterInput_, 1);
    topRow->addWidget(conflictBadge_);
    root->addLayout(topRow);

    // Hint text
    auto *hintLabel = new QLabel(QStringLiteral("双击或选中后直接按键可修改快捷键；按 Esc 或点击空白处完成输入。"), this);
    hintLabel->setObjectName(QStringLiteral("muted"));
    root->addWidget(hintLabel);

    // Table view + model + proxy
    model_ = new BindingsModel(&profile_, this);
    model_->onEdited = [this] { onBindingEdited(); };

    proxyModel_ = new QSortFilterProxyModel(this);
    proxyModel_->setSourceModel(model_);
    proxyModel_->setFilterCaseSensitivity(Qt::CaseInsensitive);
    proxyModel_->setFilterKeyColumn(-1);

    tableView_ = new QTableView(this);
    tableView_->setModel(proxyModel_);
    quesail::ui::bindViewSearchHighlight(tableView_, filterInput_);
    tableView_->setItemDelegateForColumn(3, new ShortcutDelegate(tableView_));
    tableView_->setSelectionBehavior(QAbstractItemView::SelectRows);
    tableView_->setSelectionMode(QAbstractItemView::SingleSelection);
    tableView_->setAlternatingRowColors(true);
    tableView_->setEditTriggers(QAbstractItemView::DoubleClicked | QAbstractItemView::SelectedClicked |
                                QAbstractItemView::EditKeyPressed);
    tableView_->verticalHeader()->hide();
    tableView_->verticalHeader()->setDefaultSectionSize(28);
    tableView_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    tableView_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    tableView_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    tableView_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    tableView_->horizontalHeader()->setMinimumSectionSize(120);
    root->addWidget(tableView_, 1);

    // Conflict details banner
    conflictDetailLabel_ = new QLabel(this);
    conflictDetailLabel_->setWordWrap(true);
    conflictDetailLabel_->hide();
    root->addWidget(conflictDetailLabel_);

    // Bottom button bar
    auto *footerRow = new QHBoxLayout;
    footerRow->setSpacing(8);

    importButton_ = new quesail::ui::Button(QStringLiteral("导入 JSON"), QStringLiteral("importKeymapJson"), this);
    exportButton_ = new quesail::ui::Button(QStringLiteral("导出 JSON"), QStringLiteral("exportKeymapJson"), this);
    clearShortcutButton_ = new quesail::ui::Button(QStringLiteral("清空选中"), QStringLiteral("clearShortcut"), this);
    resetPresetButton_ = new quesail::ui::Button(QStringLiteral("恢复预设"), QStringLiteral("resetKeymapPreset"), this);

    okButton_ = new quesail::ui::PushButton(QStringLiteral("确定"), this);
    okButton_->setProperty("primary", true);
    okButton_->setDefault(true);
    cancelButton_ = new quesail::ui::PushButton(QStringLiteral("取消"), this);

    footerRow->addWidget(importButton_);
    footerRow->addWidget(exportButton_);
    footerRow->addWidget(clearShortcutButton_);
    footerRow->addWidget(resetPresetButton_);
    footerRow->addStretch(1);
    footerRow->addWidget(cancelButton_);
    footerRow->addWidget(okButton_);
    root->addLayout(footerRow);

    // Signal wiring
    connect(presetSelect_, qOverload<int>(&QComboBox::currentIndexChanged), this, &KeymapDialog::onPresetChanged);
    connect(filterInput_, &QLineEdit::textChanged, proxyModel_, &QSortFilterProxyModel::setFilterFixedString);
    connect(clearShortcutButton_, &QToolButton::clicked, this, &KeymapDialog::clearSelectedShortcut);
    connect(resetPresetButton_, &QToolButton::clicked, this, &KeymapDialog::resetToBuiltinPreset);
    connect(importButton_, &QToolButton::clicked, this, &KeymapDialog::importJson);
    connect(exportButton_, &QToolButton::clicked, this, &KeymapDialog::exportJson);
    connect(okButton_, &QPushButton::clicked, this, &QDialog::accept);
    connect(cancelButton_, &QPushButton::clicked, this, &QDialog::reject);

    syncPresetSelector();
    model_->reload();
    refreshConflictIndicators();
}

KeymapDialog::~KeymapDialog() = default;

quesail::KeymapProfile KeymapDialog::profile() const {
    return profile_;
}

void KeymapDialog::onPresetChanged(int index) {
    if (index < 0)
        return;
    const auto preset = static_cast<quesail::KeymapPreset>(presetSelect_->itemData(index).toInt());
    if (preset == quesail::KeymapPreset::Custom) {
        profile_.preset = quesail::KeymapPreset::Custom;
        return;
    }
    profile_ = quesail::builtinKeymapProfile(preset);
    model_->reload();
    refreshConflictIndicators();
}

void KeymapDialog::onBindingEdited() {
    profile_.preset = quesail::KeymapPreset::Custom;
    syncPresetSelector();
    refreshConflictIndicators();
}

void KeymapDialog::clearSelectedShortcut() {
    const QModelIndex proxyIdx = tableView_->currentIndex();
    if (!proxyIdx.isValid())
        return;
    const QModelIndex srcIdx = proxyModel_->mapToSource(proxyIdx);
    if (!srcIdx.isValid())
        return;
    model_->setData(model_->index(srcIdx.row(), 3), QString(), Qt::EditRole);
}

void KeymapDialog::resetToBuiltinPreset() {
    const quesail::KeymapPreset target =
        (profile_.preset == quesail::KeymapPreset::Custom) ? quesail::KeymapPreset::Default : profile_.preset;
    profile_ = quesail::builtinKeymapProfile(target);
    syncPresetSelector();
    model_->reload();
    refreshConflictIndicators();
}

void KeymapDialog::importJson() {
    const QString path = QFileDialog::getOpenFileName(
        this, QStringLiteral("导入快捷键方案"), quesail::ui::defaultOpenDirectory(this),
        QStringLiteral("JSON 文件 (*.json);;所有文件 (*)"));
    if (path.isEmpty())
        return;

    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("导入失败"),
                                            quesail::trText(QStringLiteral("无法读取文件：\n%1")).arg(file.errorString()));
        return;
    }
    if (file.size() > kMaxKeymapJsonBytes) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("导入失败"),
                                            QStringLiteral("JSON 文件过大（超过 2 MB）"));
        return;
    }

    QJsonParseError parseError{};
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("导入失败"),
                                            quesail::trText(QStringLiteral("无效的 JSON 格式：%1")).arg(parseError.errorString()));
        return;
    }

    profile_ = quesail::keymapProfileFromJson(doc.object());
    syncPresetSelector();
    model_->reload();
    refreshConflictIndicators();
}

void KeymapDialog::exportJson() {
    const QString suggested = QStringLiteral("quesail-keymap-%1.json").arg(quesail::keymapPresetKey(profile_.preset));
    const QString path = QFileDialog::getSaveFileName(
        this, QStringLiteral("导出快捷键方案"), quesail::ui::defaultSaveFilePath(this, suggested),
        QStringLiteral("JSON 文件 (*.json)"));
    if (path.isEmpty())
        return;

    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("导出失败"),
                                            quesail::trText(QStringLiteral("无法写入文件：\n%1")).arg(file.errorString()));
        return;
    }

    const QByteArray payload = QJsonDocument(quesail::keymapProfileToJson(profile_)).toJson(QJsonDocument::Indented);
    if (file.write(payload) != payload.size() || !file.commit()) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("导出失败"),
                                            quesail::trText(QStringLiteral("保存文件失败：\n%1")).arg(file.errorString()));
        return;
    }

    quesail::ui::MessageDialog::information(this, QStringLiteral("导出成功"),
                                            quesail::trText(QStringLiteral("快捷键方案已导出到：\n%1")).arg(path));
}

void KeymapDialog::refreshConflictIndicators() {
    const auto conflicts = quesail::findShortcutConflicts(profile_);
    applyConflictBadge(conflictBadge_, conflicts.size());

    if (conflicts.isEmpty()) {
        conflictDetailLabel_->clear();
        conflictDetailLabel_->hide();
        return;
    }

    QStringList lines;
    lines.reserve(conflicts.size());
    for (const auto &c : conflicts)
        lines << QStringLiteral("%1 -> %2").arg(c.first, c.second.join(QStringLiteral(", ")));

    const auto p = quesail::ui::themePalette(quesail::ui::currentThemeMode());
    conflictDetailLabel_->setText(quesail::trText(QStringLiteral("冲突详情：%1")).arg(lines.join(QStringLiteral("；"))));
    conflictDetailLabel_->setStyleSheet(QStringLiteral("QLabel { color:%1; }").arg(p.danger));
    conflictDetailLabel_->show();
}

void KeymapDialog::syncPresetSelector() {
    const QSignalBlocker blocker(presetSelect_);
    for (int i = 0; i < presetSelect_->count(); ++i) {
        if (presetSelect_->itemData(i).toInt() == static_cast<int>(profile_.preset)) {
            presetSelect_->setCurrentIndex(i);
            return;
        }
    }
}
