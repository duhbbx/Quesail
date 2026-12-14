#include "ssh_forward_pane.hpp"
#include "quesail/i18n.hpp"
#include "components.hpp"
#include "message_dialog.hpp"
#include "quesail/ssh_tunnel.hpp"

#include <QAbstractItemView>
#include <QCheckBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QLabel>
#include <QPointer>
#include <QPushButton>
#include <QThread>
#include <QTimer>
#include <QTreeWidget>
#include <QUuid>
#include <QVBoxLayout>
#include <map>

namespace {
using quesail::SshForwardMode;
using quesail::SshPortForwardHandle;
using quesail::SshPortForwardRule;
using Icon = quesail::ui::QuickActionIcon;

struct StartForwardOutcome {
    QString ruleId;
    std::shared_ptr<SshPortForwardHandle> handle;
    QString error;
};

QString ruleIdOrMake(SshPortForwardRule &rule) {
    if (rule.id.trimmed().isEmpty()) {
        rule.id = QUuid::createUuid().toString(QUuid::Id128);
    }
    return rule.id;
}
} // namespace

class SshPortForwardPane::State {
public:
    State(SshPortForwardPane *owner, quesail::ConnectionProfile profile, SaveRulesCallback saveRules)
        : owner_(owner), profile_(std::move(profile)), saveRules_(std::move(saveRules)) {
        for (auto &rule : profile_.ssh.portForwards) {
            ruleIdOrMake(rule);
        }
        buildUi();
        refreshTable();

        pollTimer_ = new QTimer(owner_);
        QObject::connect(pollTimer_, &QTimer::timeout, owner_, [this] { pollHandles(); });
        pollTimer_->start(700);
    }

    ~State() {
        stopAll();
        alive_ = false;
    }

    QJsonObject state() const {
        return {
            {"kind", "ssh_forwards"},
            {"profileId", profile_.id}
        };
    }

    bool usesProfile(const QString &id) const {
        return profile_.id == id || profile_.ssh.jumpIds.contains(id);
    }

    int ruleCount() const { return int(profile_.ssh.portForwards.size()); }
    int activeCount() const {
        int n = 0;
        for (const auto &[id, handle] : active_) {
            Q_UNUSED(id);
            if (handle && handle->active()) ++n;
        }
        return n;
    }

private:
    void buildUi() {
        auto *root = new QVBoxLayout(owner_);
        root->setContentsMargins(10, 8, 10, 8);
        root->setSpacing(8);

        auto *header = new QHBoxLayout;
        titleLabel_ = new QLabel(quesail::trText(QStringLiteral("%1 · SSH 端口转发 (%2@%3:%4)"))
                                     .arg(profile_.name, profile_.ssh.user, profile_.ssh.host)
                                     .arg(profile_.ssh.port),
                                 owner_);
        QFont tf = titleLabel_->font();
        tf.setBold(true);
        titleLabel_->setFont(tf);
        statusLabel_ = new QLabel(QStringLiteral("就绪"), owner_);
        header->addWidget(titleLabel_, 1);
        header->addWidget(statusLabel_);
        root->addLayout(header);

        auto *toolbar = new QHBoxLayout;
        quesail::ui::compactToolbarRow(toolbar, 0, 0, 0);
        auto makeBtn = [&](const QString &text, Icon icon, auto slot) {
            auto *b = new quesail::ui::Button(text, {}, icon, owner_);
            b->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
            QObject::connect(b, &QToolButton::clicked, owner_, slot);
            toolbar->addWidget(b);
            return b;
        };
        addBtn_ = makeBtn(QStringLiteral("新增规则"), Icon::Add, [this] { addRule(); });
        editBtn_ = makeBtn(QStringLiteral("编辑规则"), Icon::Edit, [this] { editSelected(); });
        removeBtn_ = makeBtn(QStringLiteral("删除规则"), Icon::Remove, [this] { removeSelected(); });
        startBtn_ = makeBtn(QStringLiteral("启动选中"), Icon::Plug, [this] { startSelected(); });
        stopBtn_ = makeBtn(QStringLiteral("停止选中"), Icon::Stop, [this] { stopSelected(); });
        startAllBtn_ = makeBtn(QStringLiteral("全部启动"), Icon::Run, [this] { startAll(); });
        stopAllBtn_ = makeBtn(QStringLiteral("全部停止"), Icon::Disconnect, [this] { stopAll(); });
        toolbar->addStretch();
        root->addLayout(toolbar);

        tree_ = new QTreeWidget(owner_);
        tree_->setObjectName(QStringLiteral("sshForwardRulesTree"));
        tree_->setRootIsDecorated(false);
        tree_->setUniformRowHeights(true);
        tree_->setAlternatingRowColors(true);
        tree_->setSelectionMode(QAbstractItemView::SingleSelection);
        tree_->setHeaderLabels({QStringLiteral("模式"), QStringLiteral("绑定地址:端口"),
                                QStringLiteral("目标地址:端口"), QStringLiteral("状态"),
                                QStringLiteral("实测端口 / 说明")});
        tree_->header()->setStretchLastSection(true);
        QObject::connect(tree_, &QTreeWidget::itemSelectionChanged, owner_, [this] { updateButtons(); });
        QObject::connect(tree_, &QTreeWidget::itemDoubleClicked, owner_, [this] {
            if (isSelectedRunning()) stopSelected();
            else startSelected();
        });
        root->addWidget(tree_, 1);

        auto *hint = new QLabel(QStringLiteral("支持本地转发 (-L)、远程转发 (-R) 与动态 SOCKS5 代理 (-D)；修改后会自动同步到连接配置。"),
                                owner_);
        hint->setWordWrap(true);
        root->addWidget(hint);
        updateButtons();
    }

    QString selectedRuleId() const {
        auto *item = tree_ ? tree_->currentItem() : nullptr;
        return item ? item->data(0, Qt::UserRole).toString() : QString{};
    }

    int indexById(const QString &id) const {
        for (int i = 0; i < profile_.ssh.portForwards.size(); ++i) {
            if (profile_.ssh.portForwards.at(i).id == id) return i;
        }
        return -1;
    }

    bool isSelectedRunning() const {
        const QString id = selectedRuleId();
        if (id.isEmpty()) return false;
        const auto it = active_.find(id);
        return it != active_.end() && it->second && it->second->active();
    }

    void updateButtons() {
        const bool hasSel = !selectedRuleId().isEmpty();
        const bool running = isSelectedRunning();
        const bool starting = pendingStarts_.contains(selectedRuleId());
        editBtn_->setEnabled(hasSel && !running && !starting);
        removeBtn_->setEnabled(hasSel && !running && !starting);
        startBtn_->setEnabled(hasSel && !running && !starting);
        stopBtn_->setEnabled(hasSel && running);
        startAllBtn_->setEnabled(!profile_.ssh.portForwards.isEmpty());
        stopAllBtn_->setEnabled(!active_.empty());
    }

    void refreshTable() {
        const QString current = selectedRuleId();
        tree_->clear();
        for (const auto &rule : std::as_const(profile_.ssh.portForwards)) {
            const QString modeText = quesail::sshForwardModeLabel(rule.mode);
            const QString bindAddr = QStringLiteral("%1:%2")
                .arg(rule.bindHost.trimmed().isEmpty()
                         ? (rule.mode == SshForwardMode::Remote ? QStringLiteral("0.0.0.0") : QStringLiteral("127.0.0.1"))
                         : rule.bindHost.trimmed())
                .arg(rule.bindPort == 0 ? QStringLiteral("自动") : QString::number(rule.bindPort));
            const QString targetAddr = rule.mode == SshForwardMode::Dynamic
                ? QStringLiteral("SOCKS5 动态目标")
                : QStringLiteral("%1:%2").arg(rule.targetHost).arg(rule.targetPort);
            QString status = QStringLiteral("未启动");
            QString detail = rule.name;
            if (pendingStarts_.contains(rule.id)) {
                status = QStringLiteral("正在启动");
            } else if (const auto it = active_.find(rule.id); it != active_.end() && it->second) {
                if (it->second->active()) {
                    status = QStringLiteral("运行中");
                    detail = quesail::trText(QStringLiteral("端口 %1 · %2")).arg(it->second->localPort()).arg(it->second->statusText());
                } else {
                    status = QStringLiteral("已停止");
                    if (!it->second->errorText().isEmpty()) detail = it->second->errorText();
                }
            } else if (const auto errIt = lastErrors_.find(rule.id); errIt != lastErrors_.end() && !errIt->second.isEmpty()) {
                status = QStringLiteral("启动失败");
                detail = errIt->second;
            }
            auto *item = new QTreeWidgetItem(tree_, {modeText, bindAddr, targetAddr, status, detail});
            item->setData(0, Qt::UserRole, rule.id);
            if (rule.id == current) tree_->setCurrentItem(item);
        }
        statusLabel_->setText(quesail::trText(QStringLiteral("规则 %1 · 活跃 %2")).arg(ruleCount()).arg(activeCount()));
        updateButtons();
    }

    void persistRules() {
        if (saveRules_) saveRules_(profile_.id, profile_.ssh.portForwards);
    }

    std::optional<SshPortForwardRule> promptRule(const SshPortForwardRule &initial, const QString &title) {
        quesail::ui::Dialog dialog(owner_);
        dialog.setWindowTitle(title);
        auto *layout = new QVBoxLayout(&dialog);
        auto *form = new QFormLayout;

        auto *mode = new quesail::ui::Select(&dialog);
        mode->addItem(quesail::sshForwardModeLabel(SshForwardMode::Local), int(SshForwardMode::Local));
        mode->addItem(quesail::sshForwardModeLabel(SshForwardMode::Remote), int(SshForwardMode::Remote));
        mode->addItem(quesail::sshForwardModeLabel(SshForwardMode::Dynamic), int(SshForwardMode::Dynamic));
        mode->setCurrentIndex(mode->findData(int(initial.mode)));

        auto *bindHost = new quesail::ui::TextInput(&dialog);
        bindHost->setText(initial.bindHost.isEmpty() ? QStringLiteral("127.0.0.1") : initial.bindHost);

        auto *localPort = new quesail::ui::NumberInput(&dialog);
        localPort->setRange(0, 65535);
        localPort->setSpecialValueText(QStringLiteral("自动分配"));
        localPort->setValue(initial.bindPort);

        auto *targetHost = new quesail::ui::TextInput(&dialog);
        targetHost->setText(initial.targetHost.isEmpty() ? QStringLiteral("127.0.0.1") : initial.targetHost);

        auto *targetPort = new quesail::ui::NumberInput(&dialog);
        targetPort->setRange(1, 65535);
        targetPort->setValue(initial.targetPort > 0 ? initial.targetPort : 5432);

        auto *desc = new quesail::ui::TextInput(&dialog);
        desc->setText(initial.name);
        desc->setPlaceholderText(QStringLiteral("可选说明"));

        auto *autoStart = new quesail::ui::CheckBox(QStringLiteral("连接时启用"), &dialog);
        autoStart->setChecked(initial.autoStart);

        form->addRow(QStringLiteral("转发模式"), mode);
        form->addRow(QStringLiteral("绑定地址"), bindHost);
        form->addRow(QStringLiteral("监听端口"), localPort);
        form->addRow(QStringLiteral("目标主机"), targetHost);
        form->addRow(QStringLiteral("目标端口"), targetPort);
        form->addRow(QStringLiteral("备注说明"), desc);
        form->addRow(QString(), autoStart);
        layout->addLayout(form);

        const auto syncDynamic = [&] {
            const bool isDyn = static_cast<SshForwardMode>(mode->currentData().toInt()) == SshForwardMode::Dynamic;
            targetHost->setEnabled(!isDyn);
            targetPort->setEnabled(!isDyn);
        };
        QObject::connect(mode, QOverload<int>::of(&QComboBox::currentIndexChanged), &dialog, syncDynamic);
        syncDynamic();

        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
        buttons->button(QDialogButtonBox::Ok)->setText(QStringLiteral("保存"));
        buttons->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("取消"));
        QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
            const auto selectedMode = static_cast<SshForwardMode>(mode->currentData().toInt());
            if (selectedMode != SshForwardMode::Dynamic && targetHost->text().trimmed().isEmpty()) {
                targetHost->setFocus();
                return;
            }
            dialog.accept();
        });
        QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        layout->addWidget(buttons);

        if (dialog.exec() != QDialog::Accepted) return {};
        SshPortForwardRule out = initial;
        ruleIdOrMake(out);
        out.mode = static_cast<SshForwardMode>(mode->currentData().toInt());
        out.bindHost = bindHost->text().trimmed();
        out.bindPort = localPort->value();
        out.targetHost = out.mode == SshForwardMode::Dynamic ? QString{} : targetHost->text().trimmed();
        out.targetPort = out.mode == SshForwardMode::Dynamic ? 0 : targetPort->value();
        out.name = desc->text().trimmed();
        out.autoStart = autoStart->isChecked();
        return out;
    }

    void addRule() {
        SshPortForwardRule blank;
        blank.autoStart = true;
        auto edited = promptRule(blank, QStringLiteral("新增 SSH 端口转发规则"));
        if (!edited) return;
        profile_.ssh.portForwards.append(*edited);
        persistRules();
        refreshTable();
    }

    void editSelected() {
        const int idx = indexById(selectedRuleId());
        if (idx < 0 || isSelectedRunning()) return;
        auto edited = promptRule(profile_.ssh.portForwards.at(idx), QStringLiteral("编辑 SSH 端口转发规则"));
        if (!edited) return;
        profile_.ssh.portForwards[idx] = *edited;
        persistRules();
        refreshTable();
    }

    void removeSelected() {
        const QString id = selectedRuleId();
        const int idx = indexById(id);
        if (idx < 0 || isSelectedRunning()) return;
        profile_.ssh.portForwards.removeAt(idx);
        active_.erase(id);
        lastErrors_.erase(id);
        persistRules();
        refreshTable();
    }

    void startRule(const SshPortForwardRule &rule) {
        if (rule.id.isEmpty() || active_.count(rule.id) || pendingStarts_.contains(rule.id)) return;
        pendingStarts_.insert(rule.id);
        lastErrors_.erase(rule.id);
        refreshTable();

        const auto profileCopy = profile_;
        const QPointer<SshPortForwardPane> guard = owner_;
        auto *thread = QThread::create([this, guard, profileCopy, rule] {
            auto outcome = std::make_shared<StartForwardOutcome>();
            outcome->ruleId = rule.id;
            try {
                auto handle = quesail::openSshPortForward(profileCopy, rule);
                outcome->handle = std::shared_ptr<SshPortForwardHandle>(std::move(handle));
            } catch (const std::exception &e) {
                outcome->error = QString::fromUtf8(e.what());
            } catch (...) {
                outcome->error = QStringLiteral("端口转发启动失败");
            }
            if (!guard) return;
            QMetaObject::invokeMethod(guard, [this, guard, outcome] {
                if (!guard || !alive_) return;
                pendingStarts_.remove(outcome->ruleId);
                if (outcome->handle && outcome->error.isEmpty()) {
                    active_[outcome->ruleId] = outcome->handle;
                    lastErrors_.erase(outcome->ruleId);
                } else {
                    lastErrors_[outcome->ruleId] = outcome->error;
                    quesail::ui::MessageDialog::warning(owner_, QStringLiteral("端口转发失败"), outcome->error);
                }
                refreshTable();
            }, Qt::QueuedConnection);
        });
        QObject::connect(thread, &QThread::finished, thread, &QObject::deleteLater);
        thread->start();
    }

    void startSelected() {
        const int idx = indexById(selectedRuleId());
        if (idx >= 0) startRule(profile_.ssh.portForwards.at(idx));
    }

    void stopSelected() {
        const QString id = selectedRuleId();
        if (id.isEmpty()) return;
        active_.erase(id);
        refreshTable();
    }

    void startAll() {
        for (const auto &rule : std::as_const(profile_.ssh.portForwards)) {
            startRule(rule);
        }
    }

    void stopAll() {
        active_.clear();
        pendingStarts_.clear();
        if (tree_) refreshTable();
    }

    void pollHandles() {
        bool changed = false;
        for (auto it = active_.begin(); it != active_.end();) {
            if (!it->second || !it->second->active()) {
                if (it->second && !it->second->errorText().isEmpty()) {
                    lastErrors_[it->first] = it->second->errorText();
                }
                it = active_.erase(it);
                changed = true;
            } else {
                ++it;
            }
        }
        if (changed) refreshTable();
    }

    SshPortForwardPane *owner_ = nullptr;
    quesail::ConnectionProfile profile_;
    SaveRulesCallback saveRules_;
    bool alive_ = true;
    QLabel *titleLabel_ = nullptr;
    QLabel *statusLabel_ = nullptr;
    QTreeWidget *tree_ = nullptr;
    quesail::ui::Button *addBtn_ = nullptr;
    quesail::ui::Button *editBtn_ = nullptr;
    quesail::ui::Button *removeBtn_ = nullptr;
    quesail::ui::Button *startBtn_ = nullptr;
    quesail::ui::Button *stopBtn_ = nullptr;
    quesail::ui::Button *startAllBtn_ = nullptr;
    quesail::ui::Button *stopAllBtn_ = nullptr;
    QTimer *pollTimer_ = nullptr;
    std::map<QString, std::shared_ptr<SshPortForwardHandle>> active_;
    std::map<QString, QString> lastErrors_;
    QSet<QString> pendingStarts_;
};

SshPortForwardPane::SshPortForwardPane(quesail::ConnectionProfile profile,
                                       SaveRulesCallback saveRules,
                                       QWidget *parent)
    : WorkspacePane(parent), state_(std::make_unique<State>(this, std::move(profile), std::move(saveRules))) {
    setObjectName(QStringLiteral("sshPortForwardPane"));
    kind = quesail::WorkspaceTabKind::Ssh;
    profileId = state_ ? QString{} : QString{};
    // Assign after state_ moved profile into State? Re-set using saved state object cleanly.
    const auto st = state_->state();
    profileId = st.value(QStringLiteral("profileId")).toString();
}

SshPortForwardPane::~SshPortForwardPane() = default;

QJsonObject SshPortForwardPane::sessionState() const {
    return state_ ? state_->state() : QJsonObject{};
}

bool SshPortForwardPane::usesProfile(const QString &id) const {
    return state_ && state_->usesProfile(id);
}

int SshPortForwardPane::ruleCount() const {
    return state_ ? state_->ruleCount() : 0;
}

int SshPortForwardPane::activeCount() const {
    return state_ ? state_->activeCount() : 0;
}
