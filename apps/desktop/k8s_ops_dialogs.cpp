// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "k8s_ops_dialogs.hpp"
#include "components.hpp"
#include "message_dialog.hpp"
#include "quesail/i18n.hpp"

#include <QAbstractTableModel>
#include <QApplication>
#include <QClipboard>
#include <QDir>
#include <QFontDatabase>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QProcess>
#include <QScrollBar>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTimer>
#include <QVBoxLayout>

namespace {

constexpr int kMaxLogLines = 5000;
constexpr qint64 kMaxYamlBytes = 2 * 1024 * 1024;
constexpr qint64 kMaxExecBytes = 1024 * 1024;

QFont fixedMonoFont() {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    return QFontDatabase::systemFont(QFontDatabase::FixedFont);
#else
    QFontDatabase fontDb;
    return fontDb.systemFont(QFontDatabase::FixedFont);
#endif
}

QString normalizeKubeconfigPath(const QString &raw) {
    const QString trimmed = raw.trimmed();
    if (trimmed == QLatin1String("~"))
        return QDir::homePath();
    if (trimmed.startsWith(QStringLiteral("~/")))
        return QDir::homePath() + trimmed.mid(1);
    return trimmed;
}

void killAndReleaseProcess(QPointer<QProcess> &proc) {
    if (!proc)
        return;
    QProcess *raw = proc.data();
    proc.clear();
    raw->disconnect();
    raw->setParent(nullptr);
    if (raw->state() == QProcess::NotRunning) {
        raw->deleteLater();
    } else {
        QObject::connect(raw, qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
                         raw, &QObject::deleteLater);
        raw->kill();
        QTimer::singleShot(1500, raw, &QObject::deleteLater);
    }
}

void appendBoundedChunk(QByteArray &buf, const QByteArray &chunk, qint64 limit) {
    if (chunk.isEmpty())
        return;
    const qint64 remaining = limit - buf.size();
    if (remaining <= 0)
        return;
    if (chunk.size() > remaining)
        buf.append(chunk.constData(), int(remaining));
    else
        buf.append(chunk);
}

QString kindToKubectlResource(const QString &kind) {
    const QString lower = kind.trimmed().toLower();
    if (lower == QLatin1String("pod") || lower == QLatin1String("pods"))
        return QStringLiteral("pod");
    if (lower == QLatin1String("deployment") || lower == QLatin1String("deployments"))
        return QStringLiteral("deployment");
    if (lower == QLatin1String("service") || lower == QLatin1String("services"))
        return QStringLiteral("service");
    if (lower == QLatin1String("configmap") || lower == QLatin1String("configmaps"))
        return QStringLiteral("configmap");
    if (lower == QLatin1String("secret") || lower == QLatin1String("secrets"))
        return QStringLiteral("secret");
    if (lower == QLatin1String("statefulset") || lower == QLatin1String("statefulsets"))
        return QStringLiteral("statefulset");
    if (lower == QLatin1String("daemonset") || lower == QLatin1String("daemonsets"))
        return QStringLiteral("daemonset");
    if (lower == QLatin1String("replicaset") || lower == QLatin1String("replicasets"))
        return QStringLiteral("replicaset");
    return lower.isEmpty() ? QStringLiteral("pod") : lower;
}

} // namespace

QStringList applyK8sConnectionFlags(QStringList args, const K8sOpTarget &target) {
    if (args.isEmpty())
        return args;
    const QString cfg = normalizeKubeconfigPath(target.kubeconfigPath);
    if (!cfg.isEmpty())
        args = QStringList{QStringLiteral("--kubeconfig"), cfg} + args;
    if (!target.serverUrl.trimmed().isEmpty())
        args << QStringLiteral("--server") << target.serverUrl.trimmed();
    if (target.insecureSkipTlsVerify)
        args << QStringLiteral("--insecure-skip-tls-verify=true");
    if (!target.bearerToken.isEmpty())
        args << QStringLiteral("--token=%1").arg(target.bearerToken);
    return args;
}

QProcessEnvironment buildK8sProcessEnvironment(const K8sOpTarget &target) {
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    const QString cfg = normalizeKubeconfigPath(target.kubeconfigPath);
    if (!cfg.isEmpty())
        env.insert(QStringLiteral("KUBECONFIG"), cfg);
    return env;
}

QString redactK8sToken(QString text, const K8sOpTarget &target) {
    if (!target.bearerToken.isEmpty())
        text.replace(target.bearerToken, QStringLiteral("******"));
    return text;
}

// ---------------------------------------------------------------------------
// K8sLogsDialog
// ---------------------------------------------------------------------------

K8sLogsDialog::K8sLogsDialog(const K8sOpTarget &target, QWidget *parent)
    : quesail::ui::Dialog(parent), target_(target) {
    setObjectName(QStringLiteral("k8sLogsDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("实时日志：%1")).arg(target_.name));
    resize(920, 600);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(10, 10, 10, 10);
    root->setSpacing(8);

    auto *bar = new QHBoxLayout();
    bar->setSpacing(6);

    bar->addWidget(new QLabel(QStringLiteral("容器"), this));
    containerSelect_ = new quesail::ui::Select(this);
    containerSelect_->setObjectName(QStringLiteral("k8sLogsContainerSelect"));
    containerSelect_->setMinimumWidth(140);
    containerSelect_->addItem(QStringLiteral("默认容器"), QString());
    for (int i = 0; i < target_.containers.size(); ++i)
        containerSelect_->addItem(target_.containers.at(i), target_.containers.at(i));
    bar->addWidget(containerSelect_);

    bar->addWidget(new QLabel(QStringLiteral("尾部行数"), this));
    tailSpin_ = new quesail::ui::NumberInput(this);
    tailSpin_->setObjectName(QStringLiteral("k8sLogsTailSpin"));
    tailSpin_->setRange(10, 5000);
    tailSpin_->setValue(200);
    bar->addWidget(tailSpin_);

    timestampCheck_ = new quesail::ui::CheckBox(QStringLiteral("时间戳"), this);
    timestampCheck_->setObjectName(QStringLiteral("k8sLogsTimestampCheck"));
    bar->addWidget(timestampCheck_);

    autoScrollCheck_ = new quesail::ui::CheckBox(QStringLiteral("自动滚动"), this);
    autoScrollCheck_->setObjectName(QStringLiteral("k8sLogsAutoScrollCheck"));
    autoScrollCheck_->setChecked(true);
    bar->addWidget(autoScrollCheck_);

    bar->addStretch();
    startBtn_ = new quesail::ui::Button(QStringLiteral("开始跟踪"), QStringLiteral("k8sLogsStart"),
                                        quesail::ui::QuickActionIcon::Run, this);
    startBtn_->setProperty("primary", true);
    stopBtn_ = new quesail::ui::Button(QStringLiteral("停止"), QStringLiteral("k8sLogsStop"),
                                       quesail::ui::QuickActionIcon::Stop, this);
    stopBtn_->setEnabled(false);
    clearBtn_ = new quesail::ui::Button(QStringLiteral("清空"), QStringLiteral("k8sLogsClear"),
                                        quesail::ui::QuickActionIcon::Erase, this);
    copyBtn_ = new quesail::ui::Button(QStringLiteral("复制"), QStringLiteral("k8sLogsCopy"),
                                       quesail::ui::QuickActionIcon::Copy, this);
    bar->addWidget(startBtn_);
    bar->addWidget(stopBtn_);
    bar->addWidget(clearBtn_);
    bar->addWidget(copyBtn_);
    root->addLayout(bar);

    auto *filterRow = new QHBoxLayout();
    filterRow->setSpacing(6);
    filterRow->addWidget(new QLabel(QStringLiteral("实时过滤"), this));
    filterInput_ = new quesail::ui::TextInput(this);
    filterInput_->setObjectName(QStringLiteral("k8sLogsFilterInput"));
    filterInput_->setPlaceholderText(QStringLiteral("输入关键字实时筛选日志行"));
    filterRow->addWidget(filterInput_, 1);
    root->addLayout(filterRow);

    logView_ = new quesail::ui::MultiLineInput(this);
    logView_->setObjectName(QStringLiteral("k8sLogsOutputView"));
    logView_->setReadOnly(true);
    logView_->setMaximumBlockCount(kMaxLogLines);
    logView_->setFont(fixedMonoFont());
    root->addWidget(logView_, 1);

    statusLabel_ = new QLabel(QStringLiteral("就绪"), this);
    statusLabel_->setObjectName(QStringLiteral("k8sLogsStatusLabel"));
    root->addWidget(statusLabel_);

    connect(startBtn_, &QToolButton::clicked, this, &K8sLogsDialog::startStreaming);
    connect(stopBtn_, &QToolButton::clicked, this, &K8sLogsDialog::stopStreaming);
    connect(clearBtn_, &QToolButton::clicked, this, [this] {
        bufferedLines_.clear();
        pendingPartial_.clear();
        logView_->clear();
        statusLabel_->setText(QStringLiteral("已清空日志缓存"));
    });
    connect(copyBtn_, &QToolButton::clicked, this, &K8sLogsDialog::copyLogs);
    connect(filterInput_, &QLineEdit::textChanged, this, &K8sLogsDialog::rebuildFilteredView);
}

K8sLogsDialog::~K8sLogsDialog() {
    killAndReleaseProcess(process_);
}

void K8sLogsDialog::startStreaming() {
    stopStreaming();
    bufferedLines_.clear();
    pendingPartial_.clear();
    logView_->clear();

    quesail::KubeLogsOptions opts;
    opts.context = target_.context;
    opts.ns = target_.ns;
    opts.podName = target_.name;
    opts.container = containerSelect_->currentData().toString();
    opts.tailLines = tailSpin_->value();
    opts.follow = true;
    opts.timestamps = timestampCheck_->isChecked();

    QStringList args = quesail::buildKubectlLogsArgs(opts);
    if (args.isEmpty()) {
        statusLabel_->setText(QStringLiteral("Pod 名称无效"));
        return;
    }
    args = applyK8sConnectionFlags(args, target_);

    auto *proc = new QProcess(this);
    proc->setProcessEnvironment(buildK8sProcessEnvironment(target_));
    proc->setProcessChannelMode(QProcess::MergedChannels);
    process_ = proc;

    startBtn_->setEnabled(false);
    stopBtn_->setEnabled(true);
    statusLabel_->setText(quesail::trText(QStringLiteral("正在跟踪 Pod %1 日志")).arg(target_.name));

    connect(proc, &QProcess::readyReadStandardOutput, this, [this, proc] {
        const QString chunk = QString::fromUtf8(proc->readAllStandardOutput());
        pendingPartial_.append(chunk);
        int nl = -1;
        while ((nl = pendingPartial_.indexOf(QLatin1Char('\n'))) >= 0) {
            QString line = pendingPartial_.left(nl);
            if (line.endsWith(QLatin1Char('\r')))
                line.chop(1);
            pendingPartial_.remove(0, nl + 1);
            appendLogLine(redactK8sToken(line, target_));
        }
    });
    connect(proc, &QProcess::errorOccurred, this, [this, proc](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            startBtn_->setEnabled(true);
            stopBtn_->setEnabled(false);
            statusLabel_->setText(quesail::trText(QStringLiteral("无法启动 kubectl：%1")).arg(proc->errorString()));
        }
    });
    connect(proc, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this, [this](int code, QProcess::ExitStatus) {
        if (!pendingPartial_.isEmpty()) {
            appendLogLine(redactK8sToken(pendingPartial_, target_));
            pendingPartial_.clear();
        }
        startBtn_->setEnabled(true);
        stopBtn_->setEnabled(false);
        statusLabel_->setText(quesail::trText(QStringLiteral("日志流已结束（退出码 %1）")).arg(code));
        if (process_) {
            process_->deleteLater();
            process_.clear();
        }
    });

    proc->start(QStringLiteral("kubectl"), args);
}

void K8sLogsDialog::stopStreaming() {
    killAndReleaseProcess(process_);
    startBtn_->setEnabled(true);
    stopBtn_->setEnabled(false);
    statusLabel_->setText(QStringLiteral("已停止日志跟踪"));
}

void K8sLogsDialog::appendLogLine(const QString &line) {
    if (bufferedLines_.size() >= kMaxLogLines)
        bufferedLines_.removeFirst();
    bufferedLines_.append(line);

    const QString needle = filterInput_->text().trimmed();
    if (needle.isEmpty() || line.contains(needle, Qt::CaseInsensitive)) {
        logView_->appendPlainText(line);
        if (autoScrollCheck_->isChecked() && logView_->verticalScrollBar())
            logView_->verticalScrollBar()->setValue(logView_->verticalScrollBar()->maximum());
    }
}

void K8sLogsDialog::rebuildFilteredView() {
    const QString needle = filterInput_->text().trimmed();
    QStringList matched;
    matched.reserve(bufferedLines_.size());
    for (int i = 0; i < bufferedLines_.size(); ++i) {
        const QString &line = bufferedLines_.at(i);
        if (needle.isEmpty() || line.contains(needle, Qt::CaseInsensitive))
            matched.append(line);
    }
    logView_->setPlainText(matched.join(QLatin1Char('\n')));
    if (autoScrollCheck_->isChecked() && logView_->verticalScrollBar())
        logView_->verticalScrollBar()->setValue(logView_->verticalScrollBar()->maximum());
}

void K8sLogsDialog::copyLogs() {
    QApplication::clipboard()->setText(logView_->toPlainText());
    statusLabel_->setText(QStringLiteral("已复制日志内容到剪贴板"));
}

// ---------------------------------------------------------------------------
// K8sYamlDialog
// ---------------------------------------------------------------------------

K8sYamlDialog::K8sYamlDialog(const K8sOpTarget &target, QWidget *parent)
    : quesail::ui::Dialog(parent), target_(target) {
    setObjectName(QStringLiteral("k8sYamlDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("YAML 与操作：%1/%2")).arg(target_.kind, target_.name));
    resize(920, 650);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(10, 10, 10, 10);
    root->setSpacing(8);

    auto *topRow = new QHBoxLayout();
    topRow->setSpacing(6);
    reloadBtn_ = new quesail::ui::Button(QStringLiteral("重新加载"), QStringLiteral("k8sYamlReload"),
                                         quesail::ui::QuickActionIcon::Refresh, this);
    applyBtn_ = new quesail::ui::Button(QStringLiteral("应用 YAML"), QStringLiteral("k8sYamlApply"),
                                        quesail::ui::QuickActionIcon::Save, this);
    applyBtn_->setProperty("primary", true);
    stopBtn_ = new quesail::ui::Button(QStringLiteral("停止"), QStringLiteral("k8sYamlStop"),
                                       quesail::ui::QuickActionIcon::Stop, this);
    stopBtn_->setEnabled(false);
    topRow->addWidget(reloadBtn_);
    topRow->addWidget(applyBtn_);
    topRow->addWidget(stopBtn_);
    topRow->addStretch();

    const QString kindLower = kindToKubectlResource(target_.kind);
    const bool scalable = (kindLower == QLatin1String("deployment") ||
                           kindLower == QLatin1String("statefulset") ||
                           kindLower == QLatin1String("replicaset"));
    topRow->addWidget(new QLabel(QStringLiteral("副本数"), this));
    replicasSpin_ = new quesail::ui::NumberInput(this);
    replicasSpin_->setObjectName(QStringLiteral("k8sYamlReplicasSpin"));
    replicasSpin_->setRange(0, 1000);
    replicasSpin_->setValue(1);
    replicasSpin_->setEnabled(scalable);
    scaleBtn_ = new quesail::ui::Button(QStringLiteral("扩缩容"), QStringLiteral("k8sYamlScale"),
                                        quesail::ui::QuickActionIcon::Edit, this);
    scaleBtn_->setEnabled(scalable);
    restartBtn_ = new quesail::ui::Button(QStringLiteral("滚动重启"), QStringLiteral("k8sYamlRestart"),
                                          quesail::ui::QuickActionIcon::Refresh, this);
    restartBtn_->setEnabled(scalable || kindLower == QLatin1String("daemonset"));
    deleteBtn_ = new quesail::ui::Button(QStringLiteral("删除资源"), QStringLiteral("k8sYamlDelete"),
                                         quesail::ui::QuickActionIcon::Erase, this);
    topRow->addWidget(replicasSpin_);
    topRow->addWidget(scaleBtn_);
    topRow->addWidget(restartBtn_);
    topRow->addWidget(deleteBtn_);
    root->addLayout(topRow);

    diffHintLabel_ = new QLabel(QStringLiteral("未修改"), this);
    diffHintLabel_->setObjectName(QStringLiteral("k8sYamlDiffHint"));
    root->addWidget(diffHintLabel_);

    editor_ = new quesail::ui::MultiLineInput(this);
    editor_->setObjectName(QStringLiteral("k8sYamlEditor"));
    editor_->setFont(fixedMonoFont());
    root->addWidget(editor_, 1);

    statusLabel_ = new QLabel(QStringLiteral("就绪"), this);
    statusLabel_->setObjectName(QStringLiteral("k8sYamlStatusLabel"));
    root->addWidget(statusLabel_);

    connect(reloadBtn_, &QToolButton::clicked, this, &K8sYamlDialog::loadYaml);
    connect(applyBtn_, &QToolButton::clicked, this, &K8sYamlDialog::applyYaml);
    connect(scaleBtn_, &QToolButton::clicked, this, &K8sYamlDialog::scaleResource);
    connect(restartBtn_, &QToolButton::clicked, this, &K8sYamlDialog::rolloutRestart);
    connect(deleteBtn_, &QToolButton::clicked, this, &K8sYamlDialog::deleteResource);
    connect(stopBtn_, &QToolButton::clicked, this, &K8sYamlDialog::stopCommand);
    connect(editor_, &QPlainTextEdit::textChanged, this, &K8sYamlDialog::updateDiffHint);
}

K8sYamlDialog::~K8sYamlDialog() {
    killAndReleaseProcess(process_);
}

void K8sYamlDialog::setBusy(bool busy) {
    busy_ = busy;
    reloadBtn_->setEnabled(!busy);
    applyBtn_->setEnabled(!busy);
    deleteBtn_->setEnabled(!busy);
    stopBtn_->setEnabled(busy);
    const QString kindLower = kindToKubectlResource(target_.kind);
    const bool scalable = (kindLower == QLatin1String("deployment") ||
                           kindLower == QLatin1String("statefulset") ||
                           kindLower == QLatin1String("replicaset"));
    replicasSpin_->setEnabled(!busy && scalable);
    scaleBtn_->setEnabled(!busy && scalable);
    restartBtn_->setEnabled(!busy && (scalable || kindLower == QLatin1String("daemonset")));
}

void K8sYamlDialog::updateDiffHint() {
    const QString current = editor_->toPlainText();
    if (current == originalYaml_) {
        diffHintLabel_->setText(QStringLiteral("与已加载版本一致（未修改）"));
        return;
    }
    const QStringList oldLines = originalYaml_.split(QLatin1Char('\n'));
    const QStringList newLines = current.split(QLatin1Char('\n'));
    int changed = 0;
    const int minLen = qMin(oldLines.size(), newLines.size());
    for (int i = 0; i < minLen; ++i) {
        if (oldLines.at(i) != newLines.at(i))
            ++changed;
    }
    changed += qAbs(newLines.size() - oldLines.size());
    diffHintLabel_->setText(quesail::trText(QStringLiteral("已修改：约 %1 行差异（原始 %2 行，当前 %3 行）"))
                                .arg(changed)
                                .arg(oldLines.size())
                                .arg(newLines.size()));
}

void K8sYamlDialog::loadYaml() {
    const QString kindArg = kindToKubectlResource(target_.kind);
    QStringList args = quesail::buildKubectlGetYamlArgs(target_.context, target_.ns, kindArg, target_.name);
    if (args.isEmpty()) {
        statusLabel_->setText(QStringLiteral("资源参数无效"));
        return;
    }
    runCommand(applyK8sConnectionFlags(args, target_), {}, QStringLiteral("加载 YAML"), false);
}

void K8sYamlDialog::applyYaml() {
    const QByteArray yamlBytes = editor_->toPlainText().toUtf8();
    if (yamlBytes.trimmed().isEmpty()) {
        statusLabel_->setText(QStringLiteral("YAML 内容为空"));
        return;
    }
    QStringList args = quesail::buildKubectlApplyArgs(target_.context, target_.ns);
    runCommand(applyK8sConnectionFlags(args, target_), yamlBytes, QStringLiteral("应用 YAML"), true);
}

void K8sYamlDialog::scaleResource() {
    const QString kindArg = kindToKubectlResource(target_.kind);
    QStringList args = quesail::buildKubectlScaleArgs(target_.context, target_.ns, kindArg,
                                                      target_.name, replicasSpin_->value());
    if (args.isEmpty()) {
        statusLabel_->setText(QStringLiteral("扩缩容参数无效"));
        return;
    }
    runCommand(applyK8sConnectionFlags(args, target_), {}, QStringLiteral("扩缩容"), true);
}

void K8sYamlDialog::rolloutRestart() {
    const QString kindArg = kindToKubectlResource(target_.kind);
    QStringList args = quesail::buildKubectlRolloutRestartArgs(target_.context, target_.ns, kindArg, target_.name);
    if (args.isEmpty()) {
        statusLabel_->setText(QStringLiteral("滚动重启参数无效"));
        return;
    }
    runCommand(applyK8sConnectionFlags(args, target_), {}, QStringLiteral("滚动重启"), true);
}

void K8sYamlDialog::deleteResource() {
    const QString msg = quesail::trText(QStringLiteral("确认删除 %1/%2（命名空间：%3）？此操作不可撤销。"))
                            .arg(target_.kind, target_.name, target_.ns.isEmpty() ? QStringLiteral("default") : target_.ns);
    if (quesail::ui::MessageDialog::question(this, QStringLiteral("确认删除资源"), msg) != QMessageBox::Yes)
        return;
    const QString kindArg = kindToKubectlResource(target_.kind);
    QStringList args = quesail::buildKubectlDeleteArgs(target_.context, target_.ns, kindArg, target_.name);
    if (args.isEmpty()) {
        statusLabel_->setText(QStringLiteral("删除参数无效"));
        return;
    }
    runCommand(applyK8sConnectionFlags(args, target_), {}, QStringLiteral("删除资源"), false);
}

void K8sYamlDialog::stopCommand() {
    killAndReleaseProcess(process_);
    setBusy(false);
    statusLabel_->setText(QStringLiteral("已停止操作"));
}

void K8sYamlDialog::runCommand(const QStringList &args, const QByteArray &stdinBytes,
                               const QString &label, bool refreshAfterSuccess) {
    if (busy_)
        return;
    setBusy(true);
    statusLabel_->setText(quesail::trText(QStringLiteral("正在执行：%1")).arg(label));

    auto *proc = new QProcess(this);
    proc->setProcessEnvironment(buildK8sProcessEnvironment(target_));
    process_ = proc;

    auto stdoutBuf = std::make_shared<QByteArray>();
    auto stderrBuf = std::make_shared<QByteArray>();
    const bool isLoad = (label == QStringLiteral("加载 YAML"));

    connect(proc, &QProcess::readyReadStandardOutput, proc, [proc, stdoutBuf] {
        appendBoundedChunk(*stdoutBuf, proc->readAllStandardOutput(), kMaxYamlBytes);
    });
    connect(proc, &QProcess::readyReadStandardError, proc, [proc, stderrBuf] {
        appendBoundedChunk(*stderrBuf, proc->readAllStandardError(), 256 * 1024);
    });
    connect(proc, &QProcess::errorOccurred, this, [this, proc](QProcess::ProcessError err) {
        if (err == QProcess::FailedToStart) {
            setBusy(false);
            statusLabel_->setText(quesail::trText(QStringLiteral("无法启动 kubectl：%1")).arg(proc->errorString()));
            if (process_) {
                process_->deleteLater();
                process_.clear();
            }
        }
    });
    connect(proc, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
            [this, proc, stdoutBuf, stderrBuf, label, isLoad, refreshAfterSuccess](int code, QProcess::ExitStatus) {
                appendBoundedChunk(*stdoutBuf, proc->readAllStandardOutput(), kMaxYamlBytes);
                appendBoundedChunk(*stderrBuf, proc->readAllStandardError(), 256 * 1024);
                setBusy(false);
                if (process_) {
                    process_->deleteLater();
                    process_.clear();
                }
                if (code != 0) {
                    const QString err = redactK8sToken(QString::fromUtf8(*stderrBuf).trimmed(), target_);
                    statusLabel_->setText(err.isEmpty()
                                              ? quesail::trText(QStringLiteral("%1 失败（退出码 %2）")).arg(label).arg(code)
                                              : err);
                    quesail::ui::MessageDialog::warning(this, quesail::trText(QStringLiteral("%1 失败")).arg(label),
                                                        statusLabel_->text());
                    return;
                }
                if (isLoad) {
                    const QString yaml = QString::fromUtf8(*stdoutBuf);
                    originalYaml_ = yaml;
                    editor_->setPlainText(yaml);
                    updateDiffHint();
                    statusLabel_->setText(QStringLiteral("已加载最新 YAML"));
                } else {
                    const QString out = redactK8sToken(QString::fromUtf8(*stdoutBuf).trimmed(), target_);
                    statusLabel_->setText(out.isEmpty() ? quesail::trText(QStringLiteral("%1 成功")).arg(label) : out);
                    if (refreshAfterSuccess)
                        loadYaml();
                }
            });

    proc->start(QStringLiteral("kubectl"), args);
    if (!stdinBytes.isEmpty() && proc->waitForStarted(3000)) {
        proc->write(stdinBytes);
        proc->closeWriteChannel();
    }
}

// ---------------------------------------------------------------------------
// K8sEventsDialog
// ---------------------------------------------------------------------------

class K8sEventsDialog::EventsModel final : public QAbstractTableModel {
public:
    explicit EventsModel(QObject *parent = nullptr) : QAbstractTableModel(parent) {}

    void setEvents(QVector<quesail::K8sEventEntry> events) {
        beginResetModel();
        events_ = std::move(events);
        endResetModel();
    }

    const QVector<quesail::K8sEventEntry> &events() const { return events_; }

    int rowCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : events_.size();
    }

    int columnCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : 6;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case 0: return quesail::trText(QStringLiteral("类型"));
        case 1: return quesail::trText(QStringLiteral("原因"));
        case 2: return quesail::trText(QStringLiteral("对象"));
        case 3: return quesail::trText(QStringLiteral("次数"));
        case 4: return quesail::trText(QStringLiteral("最后时间"));
        case 5: return quesail::trText(QStringLiteral("消息"));
        default: return {};
        }
    }

    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override {
        if (!index.isValid() || index.row() < 0 || index.row() >= events_.size())
            return {};
        const auto &ev = events_.at(index.row());
        if (role == Qt::ForegroundRole && ev.type.compare(QLatin1String("Warning"), Qt::CaseInsensitive) == 0) {
            return QColor(quesail::activeThemeSpec().colors.warning);
        }
        if (role == Qt::DisplayRole || role == Qt::ToolTipRole) {
            switch (index.column()) {
            case 0: return ev.type;
            case 1: return ev.reason;
            case 2: return ev.involvedObject;
            case 3: return QString::number(ev.count);
            case 4: return ev.lastTimestamp;
            case 5: return ev.message;
            default: return {};
            }
        }
        return {};
    }

    QString formatText() const {
        QStringList lines;
        lines.reserve(events_.size());
        for (int i = 0; i < events_.size(); ++i) {
            const auto &e = events_.at(i);
            lines << QStringLiteral("[%1] %2 %3 (x%4) %5  %6")
                         .arg(e.type, e.reason, e.involvedObject)
                         .arg(e.count)
                         .arg(e.lastTimestamp, e.message);
        }
        return lines.join(QLatin1Char('\n'));
    }

private:
    QVector<quesail::K8sEventEntry> events_;
};

K8sEventsDialog::K8sEventsDialog(const K8sOpTarget &target, QWidget *parent)
    : quesail::ui::Dialog(parent), target_(target) {
    setObjectName(QStringLiteral("k8sEventsDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("集群事件：%1")).arg(target_.ns.isEmpty() ? QStringLiteral("default") : target_.ns));
    resize(960, 540);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(10, 10, 10, 10);
    root->setSpacing(8);

    auto *bar = new QHBoxLayout();
    bar->setSpacing(6);
    bar->addWidget(new QLabel(QStringLiteral("字段过滤"), this));
    fieldFilterInput_ = new quesail::ui::TextInput(this);
    fieldFilterInput_->setObjectName(QStringLiteral("k8sEventsFieldFilter"));
    fieldFilterInput_->setPlaceholderText(QStringLiteral("例如 involvedObject.name=my-pod"));
    if (!target_.name.isEmpty())
        fieldFilterInput_->setText(QStringLiteral("involvedObject.name=%1").arg(target_.name));
    bar->addWidget(fieldFilterInput_, 1);

    refreshBtn_ = new quesail::ui::Button(QStringLiteral("刷新"), QStringLiteral("k8sEventsRefresh"),
                                          quesail::ui::QuickActionIcon::Refresh, this);
    refreshBtn_->setProperty("primary", true);
    stopBtn_ = new quesail::ui::Button(QStringLiteral("停止"), QStringLiteral("k8sEventsStop"),
                                       quesail::ui::QuickActionIcon::Stop, this);
    stopBtn_->setEnabled(false);
    copyBtn_ = new quesail::ui::Button(QStringLiteral("复制"), QStringLiteral("k8sEventsCopy"),
                                       quesail::ui::QuickActionIcon::Copy, this);
    bar->addWidget(refreshBtn_);
    bar->addWidget(stopBtn_);
    bar->addWidget(copyBtn_);
    root->addLayout(bar);

    model_ = new EventsModel(this);
    table_ = new quesail::ui::ObjectGrid(this);
    table_->setObjectName(QStringLiteral("k8sEventsTable"));
    table_->setModel(model_);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setAlternatingRowColors(true);
    table_->verticalHeader()->hide();
    table_->horizontalHeader()->setStretchLastSection(true);
    table_->setColumnWidth(0, 80);
    table_->setColumnWidth(1, 130);
    table_->setColumnWidth(2, 210);
    table_->setColumnWidth(3, 60);
    table_->setColumnWidth(4, 165);
    root->addWidget(table_, 1);

    statusLabel_ = new QLabel(QStringLiteral("就绪"), this);
    root->addWidget(statusLabel_);

    connect(refreshBtn_, &QToolButton::clicked, this, &K8sEventsDialog::refreshEvents);
    connect(stopBtn_, &QToolButton::clicked, this, &K8sEventsDialog::stopProcess);
    connect(copyBtn_, &QToolButton::clicked, this, &K8sEventsDialog::copyEvents);
    quesail::ui::bindThemeRefresh(this, [this] {
        if (table_ && table_->viewport())
            table_->viewport()->update();
    });
}

K8sEventsDialog::~K8sEventsDialog() {
    killAndReleaseProcess(process_);
}

void K8sEventsDialog::refreshEvents() {
    stopProcess();
    QStringList args = quesail::buildKubectlEventsArgs(target_.context, target_.ns,
                                                       fieldFilterInput_->text().trimmed());
    args = applyK8sConnectionFlags(args, target_);

    auto *proc = new QProcess(this);
    proc->setProcessEnvironment(buildK8sProcessEnvironment(target_));
    process_ = proc;
    auto stdoutBuf = std::make_shared<QByteArray>();
    auto stderrBuf = std::make_shared<QByteArray>();

    refreshBtn_->setEnabled(false);
    stopBtn_->setEnabled(true);
    statusLabel_->setText(QStringLiteral("正在获取事件列表"));

    connect(proc, &QProcess::readyReadStandardOutput, proc, [proc, stdoutBuf] {
        appendBoundedChunk(*stdoutBuf, proc->readAllStandardOutput(), quesail::kMaxInfraCommandOutputBytes);
    });
    connect(proc, &QProcess::readyReadStandardError, proc, [proc, stderrBuf] {
        appendBoundedChunk(*stderrBuf, proc->readAllStandardError(), 256 * 1024);
    });
    connect(proc, &QProcess::errorOccurred, this, [this, proc](QProcess::ProcessError err) {
        if (err == QProcess::FailedToStart) {
            refreshBtn_->setEnabled(true);
            stopBtn_->setEnabled(false);
            statusLabel_->setText(quesail::trText(QStringLiteral("无法启动 kubectl：%1")).arg(proc->errorString()));
        }
    });
    connect(proc, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
            [this, proc, stdoutBuf, stderrBuf](int code, QProcess::ExitStatus) {
                appendBoundedChunk(*stdoutBuf, proc->readAllStandardOutput(), quesail::kMaxInfraCommandOutputBytes);
                appendBoundedChunk(*stderrBuf, proc->readAllStandardError(), 256 * 1024);
                refreshBtn_->setEnabled(true);
                stopBtn_->setEnabled(false);
                if (process_) {
                    process_->deleteLater();
                    process_.clear();
                }
                if (code != 0) {
                    const QString err = redactK8sToken(QString::fromUtf8(*stderrBuf).trimmed(), target_);
                    statusLabel_->setText(err.isEmpty()
                                              ? quesail::trText(QStringLiteral("获取事件失败（退出码 %1）")).arg(code)
                                              : err);
                    return;
                }
                const auto events = quesail::parseK8sEventsJson(*stdoutBuf);
                model_->setEvents(events);
                statusLabel_->setText(quesail::trText(QStringLiteral("共加载 %1 条事件")).arg(events.size()));
            });

    proc->start(QStringLiteral("kubectl"), args);
}

void K8sEventsDialog::stopProcess() {
    killAndReleaseProcess(process_);
    refreshBtn_->setEnabled(true);
    stopBtn_->setEnabled(false);
}

void K8sEventsDialog::copyEvents() {
    QApplication::clipboard()->setText(model_->formatText());
    statusLabel_->setText(QStringLiteral("已复制事件列表到剪贴板"));
}

// ---------------------------------------------------------------------------
// K8sPortForwardDialog
// ---------------------------------------------------------------------------

K8sPortForwardDialog::K8sPortForwardDialog(const K8sOpTarget &target, QWidget *parent)
    : quesail::ui::Dialog(parent), target_(target) {
    setObjectName(QStringLiteral("k8sPortForwardDialog"));
    setWindowTitle(QStringLiteral("Kubernetes 端口转发管理"));
    resize(840, 460);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(10, 10, 10, 10);
    root->setSpacing(8);

    auto *form = new QGridLayout();
    form->setHorizontalSpacing(8);
    form->setVerticalSpacing(6);

    resourceTypeSelect_ = new quesail::ui::Select(this);
    resourceTypeSelect_->addItem(QStringLiteral("Pod (pod)"), QStringLiteral("pod"));
    resourceTypeSelect_->addItem(QStringLiteral("Service (svc)"), QStringLiteral("svc"));
    resourceTypeSelect_->addItem(QStringLiteral("Deployment (deploy)"), QStringLiteral("deploy"));
    resourceTypeSelect_->addItem(QStringLiteral("StatefulSet (sts)"), QStringLiteral("sts"));
    const QString kLower = kindToKubectlResource(target_.kind);
    if (kLower == QLatin1String("service"))
        resourceTypeSelect_->setCurrentIndex(1);
    else if (kLower == QLatin1String("deployment"))
        resourceTypeSelect_->setCurrentIndex(2);
    else if (kLower == QLatin1String("statefulset"))
        resourceTypeSelect_->setCurrentIndex(3);

    resourceNameInput_ = new quesail::ui::TextInput(this);
    resourceNameInput_->setText(target_.name);
    resourceNameInput_->setPlaceholderText(QStringLiteral("资源名称"));

    listenAddressInput_ = new quesail::ui::TextInput(this);
    listenAddressInput_->setText(QStringLiteral("127.0.0.1"));

    localPortSpin_ = new quesail::ui::NumberInput(this);
    localPortSpin_->setRange(1, 65535);
    localPortSpin_->setValue(8080);

    remotePortSpin_ = new quesail::ui::NumberInput(this);
    remotePortSpin_->setRange(1, 65535);
    remotePortSpin_->setValue(80);

    form->addWidget(new QLabel(QStringLiteral("资源类型"), this), 0, 0);
    form->addWidget(resourceTypeSelect_, 0, 1);
    form->addWidget(new QLabel(QStringLiteral("资源名称"), this), 0, 2);
    form->addWidget(resourceNameInput_, 0, 3);
    form->addWidget(new QLabel(QStringLiteral("监听地址"), this), 1, 0);
    form->addWidget(listenAddressInput_, 1, 1);
    form->addWidget(new QLabel(QStringLiteral("本地端口"), this), 1, 2);
    form->addWidget(localPortSpin_, 1, 3);
    form->addWidget(new QLabel(QStringLiteral("远端端口"), this), 1, 4);
    form->addWidget(remotePortSpin_, 1, 5);
    form->setColumnStretch(3, 1);
    root->addLayout(form);

    auto *btnRow = new QHBoxLayout();
    btnRow->setSpacing(6);
    startBtn_ = new quesail::ui::Button(QStringLiteral("启动转发"), QStringLiteral("k8sPfStart"),
                                        quesail::ui::QuickActionIcon::Run, this);
    startBtn_->setProperty("primary", true);
    stopBtn_ = new quesail::ui::Button(QStringLiteral("停止选中"), QStringLiteral("k8sPfStop"),
                                       quesail::ui::QuickActionIcon::Stop, this);
    removeBtn_ = new quesail::ui::Button(QStringLiteral("移除记录"), QStringLiteral("k8sPfRemove"),
                                         quesail::ui::QuickActionIcon::Erase, this);
    btnRow->addWidget(startBtn_);
    btnRow->addWidget(stopBtn_);
    btnRow->addWidget(removeBtn_);
    btnRow->addStretch();
    root->addLayout(btnRow);

    table_ = new QTableWidget(0, 3, this);
    table_->setObjectName(QStringLiteral("k8sPfTable"));
    table_->setHorizontalHeaderLabels(QStringList{QStringLiteral("映射"), QStringLiteral("状态"), QStringLiteral("命令")});
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->verticalHeader()->hide();
    table_->horizontalHeader()->setStretchLastSection(true);
    table_->setColumnWidth(0, 230);
    table_->setColumnWidth(1, 140);
    root->addWidget(table_, 1);

    statusLabel_ = new QLabel(QStringLiteral("关闭窗口时将自动停止全部转发进程"), this);
    root->addWidget(statusLabel_);

    connect(startBtn_, &QToolButton::clicked, this, &K8sPortForwardDialog::startForward);
    connect(stopBtn_, &QToolButton::clicked, this, &K8sPortForwardDialog::stopSelected);
    connect(removeBtn_, &QToolButton::clicked, this, &K8sPortForwardDialog::removeSelected);
}

K8sPortForwardDialog::~K8sPortForwardDialog() {
    stopAll();
}

void K8sPortForwardDialog::startForward() {
    quesail::KubePortForwardSpec spec;
    spec.contextName = target_.context;
    spec.namespaceName = target_.ns;
    spec.resourceType = resourceTypeSelect_->currentData().toString();
    spec.resourceName = resourceNameInput_->text().trimmed();
    spec.localPort = localPortSpin_->value();
    spec.remotePort = remotePortSpin_->value();
    spec.listenAddress = listenAddressInput_->text().trimmed();

    const quesail::KubePortForwardCommand cmd = quesail::buildKubePortForwardCommand(spec);
    if (!cmd.valid) {
        statusLabel_->setText(cmd.error);
        quesail::ui::MessageDialog::warning(this, QStringLiteral("端口转发参数无效"), cmd.error);
        return;
    }

    auto *proc = new QProcess(this);
    proc->setProcessEnvironment(buildK8sProcessEnvironment(target_));
    proc->setProcessChannelMode(QProcess::MergedChannels);

    ForwardRow row;
    row.label = QStringLiteral("%1/%2 %3:%4")
                    .arg(spec.resourceType, spec.resourceName)
                    .arg(spec.localPort)
                    .arg(spec.remotePort);
    row.displayCmd = cmd.displayCommand;
    row.status = QStringLiteral("运行中");
    row.process = proc;
    rows_.append(row);
    refreshTable();

    QPointer<QProcess> procGuard(proc);
    connect(proc, &QProcess::errorOccurred, this, [this, procGuard](QProcess::ProcessError err) {
        if (err != QProcess::FailedToStart)
            return;
        for (int i = 0; i < rows_.size(); ++i) {
            if (rows_.at(i).process == procGuard) {
                rows_[i].status = QStringLiteral("启动失败");
                break;
            }
        }
        refreshTable();
    });
    connect(proc, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
            [this, procGuard](int code, QProcess::ExitStatus) {
                for (int i = 0; i < rows_.size(); ++i) {
                    if (rows_.at(i).process == procGuard) {
                        rows_[i].status = quesail::trText(QStringLiteral("已结束 (%1)")).arg(code);
                        rows_[i].process.clear();
                        break;
                    }
                }
                if (procGuard)
                    procGuard->deleteLater();
                refreshTable();
            });

    const QStringList args = applyK8sConnectionFlags(cmd.arguments, target_);
    proc->start(cmd.program, args);
    statusLabel_->setText(quesail::trText(QStringLiteral("已启动转发：%1")).arg(row.label));
}

void K8sPortForwardDialog::stopSelected() {
    const int idx = table_->currentRow();
    if (idx < 0 || idx >= rows_.size())
        return;
    killAndReleaseProcess(rows_[idx].process);
    rows_[idx].status = QStringLiteral("已停止");
    refreshTable();
}

void K8sPortForwardDialog::removeSelected() {
    const int idx = table_->currentRow();
    if (idx < 0 || idx >= rows_.size())
        return;
    killAndReleaseProcess(rows_[idx].process);
    rows_.removeAt(idx);
    refreshTable();
}

void K8sPortForwardDialog::stopAll() {
    for (int i = 0; i < rows_.size(); ++i)
        killAndReleaseProcess(rows_[i].process);
}

void K8sPortForwardDialog::refreshTable() {
    table_->setRowCount(rows_.size());
    for (int i = 0; i < rows_.size(); ++i) {
        const auto &r = rows_.at(i);
        table_->setItem(i, 0, new QTableWidgetItem(r.label));
        table_->setItem(i, 1, new QTableWidgetItem(r.status));
        table_->setItem(i, 2, new QTableWidgetItem(r.displayCmd));
    }
}

// ---------------------------------------------------------------------------
// K8sExecDialog
// ---------------------------------------------------------------------------

K8sExecDialog::K8sExecDialog(const K8sOpTarget &target, QWidget *parent)
    : quesail::ui::Dialog(parent), target_(target) {
    setObjectName(QStringLiteral("k8sExecDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("容器命令执行：%1")).arg(target_.name));
    resize(860, 520);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(10, 10, 10, 10);
    root->setSpacing(8);

    auto *topRow = new QHBoxLayout();
    topRow->setSpacing(6);
    topRow->addWidget(new QLabel(QStringLiteral("容器"), this));
    containerSelect_ = new quesail::ui::Select(this);
    containerSelect_->setMinimumWidth(140);
    containerSelect_->addItem(QStringLiteral("默认容器"), QString());
    for (int i = 0; i < target_.containers.size(); ++i)
        containerSelect_->addItem(target_.containers.at(i), target_.containers.at(i));
    topRow->addWidget(containerSelect_);

    commandInput_ = new quesail::ui::TextInput(this);
    commandInput_->setObjectName(QStringLiteral("k8sExecCommandInput"));
    commandInput_->setPlaceholderText(QStringLiteral("输入 shell 命令，例如 ls -la /app"));
    topRow->addWidget(commandInput_, 1);

    runBtn_ = new quesail::ui::Button(QStringLiteral("执行"), QStringLiteral("k8sExecRun"),
                                      quesail::ui::QuickActionIcon::Run, this);
    runBtn_->setProperty("primary", true);
    stopBtn_ = new quesail::ui::Button(QStringLiteral("停止"), QStringLiteral("k8sExecStop"),
                                       quesail::ui::QuickActionIcon::Stop, this);
    stopBtn_->setEnabled(false);
    clearBtn_ = new quesail::ui::Button(QStringLiteral("清空"), QStringLiteral("k8sExecClear"),
                                        quesail::ui::QuickActionIcon::Erase, this);
    copyBtn_ = new quesail::ui::Button(QStringLiteral("复制"), QStringLiteral("k8sExecCopy"),
                                       quesail::ui::QuickActionIcon::Copy, this);
    topRow->addWidget(runBtn_);
    topRow->addWidget(stopBtn_);
    topRow->addWidget(clearBtn_);
    topRow->addWidget(copyBtn_);
    root->addLayout(topRow);

    outputView_ = new quesail::ui::MultiLineInput(this);
    outputView_->setObjectName(QStringLiteral("k8sExecOutputView"));
    outputView_->setReadOnly(true);
    outputView_->setFont(fixedMonoFont());
    root->addWidget(outputView_, 1);

    statusLabel_ = new QLabel(QStringLiteral("就绪（以非交互 sh -c 方式执行）"), this);
    root->addWidget(statusLabel_);

    connect(runBtn_, &QToolButton::clicked, this, &K8sExecDialog::executeCommand);
    connect(commandInput_, &QLineEdit::returnPressed, this, &K8sExecDialog::executeCommand);
    connect(stopBtn_, &QToolButton::clicked, this, &K8sExecDialog::stopCommand);
    connect(clearBtn_, &QToolButton::clicked, outputView_, &QPlainTextEdit::clear);
    connect(copyBtn_, &QToolButton::clicked, this, &K8sExecDialog::copyOutput);
}

K8sExecDialog::~K8sExecDialog() {
    killAndReleaseProcess(process_);
}

void K8sExecDialog::executeCommand() {
    stopCommand();
    const QString cmd = commandInput_->text().trimmed();
    if (cmd.isEmpty()) {
        statusLabel_->setText(QStringLiteral("请输入要执行的命令"));
        return;
    }
    QStringList args = quesail::buildKubectlExecArgs(target_.context, target_.ns, target_.name,
                                                     containerSelect_->currentData().toString(), cmd);
    if (args.isEmpty()) {
        statusLabel_->setText(QStringLiteral("命令参数无效"));
        return;
    }
    args = applyK8sConnectionFlags(args, target_);

    auto *proc = new QProcess(this);
    proc->setProcessEnvironment(buildK8sProcessEnvironment(target_));
    proc->setProcessChannelMode(QProcess::MergedChannels);
    process_ = proc;
    auto outBuf = std::make_shared<QByteArray>();

    runBtn_->setEnabled(false);
    stopBtn_->setEnabled(true);
    outputView_->clear();
    statusLabel_->setText(quesail::trText(QStringLiteral("正在执行：%1")).arg(cmd));

    connect(proc, &QProcess::readyReadStandardOutput, this, [this, proc, outBuf] {
        const QByteArray chunk = proc->readAllStandardOutput();
        appendBoundedChunk(*outBuf, chunk, kMaxExecBytes);
        outputView_->appendPlainText(redactK8sToken(QString::fromUtf8(chunk), target_));
    });
    connect(proc, &QProcess::errorOccurred, this, [this, proc](QProcess::ProcessError err) {
        if (err == QProcess::FailedToStart) {
            runBtn_->setEnabled(true);
            stopBtn_->setEnabled(false);
            statusLabel_->setText(quesail::trText(QStringLiteral("无法启动 kubectl：%1")).arg(proc->errorString()));
        }
    });
    connect(proc, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this, [this](int code, QProcess::ExitStatus) {
        runBtn_->setEnabled(true);
        stopBtn_->setEnabled(false);
        statusLabel_->setText(quesail::trText(QStringLiteral("执行完成（退出码 %1）")).arg(code));
        if (process_) {
            process_->deleteLater();
            process_.clear();
        }
    });

    proc->start(QStringLiteral("kubectl"), args);
}

void K8sExecDialog::stopCommand() {
    killAndReleaseProcess(process_);
    runBtn_->setEnabled(true);
    stopBtn_->setEnabled(false);
}

void K8sExecDialog::copyOutput() {
    QApplication::clipboard()->setText(outputView_->toPlainText());
    statusLabel_->setText(QStringLiteral("已复制执行输出到剪贴板"));
}
