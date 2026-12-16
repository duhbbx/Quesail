#include "ssh_command_guard.hpp"

#include "quesail/i18n.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <algorithm>

namespace quesail::ui {
namespace {

constexpr int kMaxInspectLines = 500;
constexpr int kMaxLineChars = 8192;

int actionPriority(SshGuardAction action) {
    switch (action) {
    case SshGuardAction::Allow:
        return 0;
    case SshGuardAction::Warn:
        return 1;
    case SshGuardAction::Confirm:
        return 2;
    case SshGuardAction::Block:
        return 3;
    }
    return 0;
}

QString actionToKey(SshGuardAction action) {
    switch (action) {
    case SshGuardAction::Allow:
        return QStringLiteral("allow");
    case SshGuardAction::Warn:
        return QStringLiteral("warn");
    case SshGuardAction::Confirm:
        return QStringLiteral("confirm");
    case SshGuardAction::Block:
        return QStringLiteral("block");
    }
    return QStringLiteral("allow");
}

std::optional<SshGuardAction> actionFromKey(const QString &key) {
    const QString k = key.trimmed().toLower();
    if (k == QLatin1String("allow"))
        return SshGuardAction::Allow;
    if (k == QLatin1String("warn"))
        return SshGuardAction::Warn;
    if (k == QLatin1String("confirm"))
        return SshGuardAction::Confirm;
    if (k == QLatin1String("block"))
        return SshGuardAction::Block;
    return std::nullopt;
}

QString severityToKey(SshRuleSeverity severity) {
    switch (severity) {
    case SshRuleSeverity::Medium:
        return QStringLiteral("medium");
    case SshRuleSeverity::High:
        return QStringLiteral("high");
    case SshRuleSeverity::Critical:
        return QStringLiteral("critical");
    }
    return QStringLiteral("high");
}

SshRuleSeverity severityFromKey(const QString &key) {
    const QString k = key.trimmed().toLower();
    if (k == QLatin1String("medium"))
        return SshRuleSeverity::Medium;
    if (k == QLatin1String("critical"))
        return SshRuleSeverity::Critical;
    return SshRuleSeverity::High;
}

} // namespace

SshCommandGuard::SshCommandGuard() {
    resetDefaultRules();
}

void SshCommandGuard::setRules(const QVector<SshCommandRule> &rules) {
    rules_ = rules;
    rebuildCompiled();
}

void SshCommandGuard::resetDefaultRules() {
    rules_ = defaultRules();
    rebuildCompiled();
}

void SshCommandGuard::rebuildCompiled() {
    compiled_.clear();
    compiled_.reserve(rules_.size());
    for (const auto &rule : std::as_const(rules_)) {
        if (!rule.enabled || rule.pattern.trimmed().isEmpty())
            continue;
        QRegularExpression::PatternOptions opts = QRegularExpression::NoPatternOption;
        if (!rule.caseSensitive)
            opts |= QRegularExpression::CaseInsensitiveOption;
        QRegularExpression re(rule.pattern, opts);
        if (!re.isValid())
            continue;
        compiled_.push_back({rule, std::move(re)});
    }
}

QVector<SshCommandRule> SshCommandGuard::defaultRules() {
    return {
        {QStringLiteral("rm-rf-root"),
         QStringLiteral("递归强制删除根目录或主目录"),
         QStringLiteral(R"(\brm\b[^\n;|&]*(?:-[A-Za-z]*(?:r[A-Za-z]*f|f[A-Za-z]*r)[A-Za-z]*|--recursive\b[^\n;|&]*--force\b|--no-preserve-root)[^\n;|&]*(?:\s+/(?:\*|\s|$|[;|&])|\s+~/?(?:\s|$|[;|&])))"),
         SshRuleSeverity::Critical,
         false,
         true,
         QStringLiteral("可能瞬间清空根目录或用户主目录全部文件，不可恢复。"),
         std::nullopt,
         std::nullopt,
         std::nullopt},
        {QStringLiteral("mkfs-format"),
         QStringLiteral("格式化磁盘分区 (mkfs)"),
         QStringLiteral(R"((?:^|[;|&(\s])(?:sudo\s+)?mkfs(?:\.[A-Za-z0-9_+-]+)?\b)"),
         SshRuleSeverity::Critical,
         false,
         true,
         QStringLiteral("会直接重建文件系统并破坏目标设备上的现有数据。"),
         std::nullopt,
         std::nullopt,
         std::nullopt},
        {QStringLiteral("dd-raw-device"),
         QStringLiteral("裸设备块写入 (dd of=/dev/)"),
         QStringLiteral(R"(\bdd\b[^\n;|&]*\bof=/dev/)"),
         SshRuleSeverity::Critical,
         false,
         true,
         QStringLiteral("直接覆写块设备扇区，极易损坏分区表或系统盘。"),
         std::nullopt,
         std::nullopt,
         std::nullopt},
        {QStringLiteral("wipefs-disk"),
         QStringLiteral("擦除文件系统签名 (wipefs)"),
         QStringLiteral(R"((?:^|[;|&(\s])(?:sudo\s+)?wipefs\b)"),
         SshRuleSeverity::Critical,
         false,
         true,
         QStringLiteral("将擦除磁盘或分区魔数签名，导致卷无法挂载。"),
         std::nullopt,
         std::nullopt,
         std::nullopt},
        {QStringLiteral("fork-bomb"),
         QStringLiteral("Fork 炸弹进程耗尽"),
         QStringLiteral(R"(:\s*\(\s*\)\s*\{\s*:\s*\|\s*:\s*&\s*\}\s*;?\s*:)"),
         SshRuleSeverity::Critical,
         true,
         true,
         QStringLiteral("指数级派生子进程，将迅速耗尽宿主机 PID 与内存资源。"),
         std::nullopt,
         std::nullopt,
         std::nullopt},
        {QStringLiteral("host-power-cycle"),
         QStringLiteral("宿主机关机或重启"),
         QStringLiteral(R"((?:^|[;|&(\s])(?:sudo\s+)?(?:shutdown|reboot|poweroff|halt)\b|\binit\s+[06]\b)"),
         SshRuleSeverity::High,
         false,
         true,
         QStringLiteral("将中断当前主机所有业务进程与远程会话。"),
         std::nullopt,
         std::nullopt,
         std::nullopt},
        {QStringLiteral("firewall-flush"),
         QStringLiteral("清空防火墙规则 (iptables -F / nft / ufw)"),
         QStringLiteral(R"(\biptables\b[^\n;|&]*(?:-F\b|--flush\b)|\bnft\s+flush\s+ruleset\b|\bufw\s+disable\b)"),
         SshRuleSeverity::High,
         false,
         true,
         QStringLiteral("可能立即阻断默认策略或暴露全部端口。"),
         std::nullopt,
         std::nullopt,
         std::nullopt},
        {QStringLiteral("systemctl-stop"),
         QStringLiteral("停止或禁用系统服务 (systemctl stop)"),
         QStringLiteral(R"(\bsystemctl\s+(?:stop|disable|mask)\b|\bservice\s+\S+\s+stop\b)"),
         SshRuleSeverity::High,
         false,
         true,
         QStringLiteral("可能中断核心守护进程或数据库/代理服务。"),
         std::nullopt,
         std::nullopt,
         std::nullopt},
        {QStringLiteral("recursive-perm-root"),
         QStringLiteral("根目录递归修改权限或属主 (chmod/chown -R /)"),
         QStringLiteral(R"(\b(?:chmod|chown)\b[^\n;|&]*-[A-Za-z]*R[A-Za-z]*[^\n;|&]*\s+/(?:\s|$|[;|&*]))"),
         SshRuleSeverity::High,
         false,
         true,
         QStringLiteral("递归更改根目录下系统文件权限或属主，可能导致系统与 SSH 不可用。"),
         std::nullopt,
         std::nullopt,
         std::nullopt},
        {QStringLiteral("pipe-remote-script"),
         QStringLiteral("远程脚本或 Base64 管道直接执行"),
         QStringLiteral(R"((?:\b(?:curl|wget)\b[^\n|]*|\bbase64\s+(?:-d|--decode)\b[^\n|]*)\|\s*(?:sudo\s+)?(?:sh|bash|zsh|dash|ksh)\b)"),
         SshRuleSeverity::High,
         false,
         true,
         QStringLiteral("直接通过管道执行未审查的远端脚本或解码载荷，存在高风险误操作隐患。"),
         std::nullopt,
         std::nullopt,
         std::nullopt},
        {QStringLiteral("redis-flushall"),
         QStringLiteral("Redis 清空全实例数据 (FLUSHALL / FLUSHDB)"),
         QStringLiteral(R"(\b(?:FLUSHALL|FLUSHDB)\b)"),
         SshRuleSeverity::High,
         false,
         true,
         QStringLiteral("将清空 Redis 数据库或整个实例的所有键值数据。"),
         std::nullopt,
         std::nullopt,
         std::nullopt},
        {QStringLiteral("kubectl-delete"),
         QStringLiteral("Kubernetes 资源删除 (kubectl delete)"),
         QStringLiteral(R"(\bkubectl\s+delete\b|\bhelm\s+uninstall\b)"),
         SshRuleSeverity::High,
         false,
         true,
         QStringLiteral("将删除集群工作负载、命名空间或持久化资源。"),
         std::nullopt,
         std::nullopt,
         std::nullopt},
    };
}

SshGuardAction SshCommandGuard::resolveActionForEnvironment(const SshCommandRule &rule,
                                                            quesail::SshEnvironment env) {
    switch (env) {
    case quesail::SshEnvironment::Development:
        if (rule.devAction.has_value())
            return *rule.devAction;
        return rule.severity == SshRuleSeverity::Critical ? SshGuardAction::Warn : SshGuardAction::Allow;
    case quesail::SshEnvironment::Test:
    case quesail::SshEnvironment::Inherit:
        if (rule.testAction.has_value())
            return *rule.testAction;
        return rule.severity == SshRuleSeverity::Medium ? SshGuardAction::Warn : SshGuardAction::Confirm;
    case quesail::SshEnvironment::Production:
        if (rule.prodAction.has_value())
            return *rule.prodAction;
        return rule.severity == SshRuleSeverity::Critical ? SshGuardAction::Block : SshGuardAction::Confirm;
    }
    return SshGuardAction::Confirm;
}

QString SshCommandGuard::actionLabel(SshGuardAction action) {
    switch (action) {
    case SshGuardAction::Allow:
        return QStringLiteral("放行");
    case SshGuardAction::Warn:
        return QStringLiteral("警示");
    case SshGuardAction::Confirm:
        return QStringLiteral("二次确认");
    case SshGuardAction::Block:
        return QStringLiteral("阻断");
    }
    return QStringLiteral("放行");
}

QString SshCommandGuard::severityLabel(SshRuleSeverity severity) {
    switch (severity) {
    case SshRuleSeverity::Medium:
        return QStringLiteral("中危");
    case SshRuleSeverity::High:
        return QStringLiteral("高危");
    case SshRuleSeverity::Critical:
        return QStringLiteral("极危");
    }
    return QStringLiteral("高危");
}

QString SshCommandGuard::extractCommandFromPromptLine(const QString &screenLine) {
    const QString trimmed = screenLine.trimmed();
    if (trimmed.isEmpty())
        return {};
    static const QRegularExpression promptRe(
        QStringLiteral(R"(^(?:\[?[^\]\s@]+@[^\]:\s]+(?:\s+[^\]\s]+)?\]?|\S+@\S+[^#$%>]*|[A-Za-z0-9_.\-]+)\s*[#$%>]\s+(.*)$)"));
    const auto m = promptRe.match(trimmed);
    if (m.hasMatch())
        return m.captured(1).trimmed();
    // Password prompts should never be interpreted as shell commands
    static const QRegularExpression passwordPromptRe(
        QStringLiteral(R"((?:password|passphrase|pin|密码)\s*:?\s*$)"),
        QRegularExpression::CaseInsensitiveOption);
    if (passwordPromptRe.match(trimmed).hasMatch())
        return {};
    return trimmed;
}

SshGuardEvaluation SshCommandGuard::evaluateInput(const QString &input,
                                                  quesail::SshEnvironment env,
                                                  bool alternateScreen) const {
    SshGuardEvaluation eval;
    if (alternateScreen) {
        eval.silencedByAlternateScreen = true;
        return eval;
    }
    if (input.trimmed().isEmpty())
        return eval;

    QString normalized = input;
    normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    normalized.replace(QLatin1Char('\r'), QLatin1Char('\n'));

    const QStringList lines = normalized.split(QLatin1Char('\n'));
    eval.isMultiLine = lines.size() > 1;

    const int lineCap = qMin(lines.size(), kMaxInspectLines);
    for (int i = 0; i < lineCap; ++i) {
        QString line = lines.at(i).trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#')))
            continue;
        if (line.size() > kMaxLineChars)
            line = line.left(kMaxLineChars);

        for (const auto &entry : std::as_const(compiled_)) {
            const auto match = entry.regex.match(line);
            if (!match.hasMatch())
                continue;
            const SshGuardAction act = resolveActionForEnvironment(entry.rule, env);
            if (act == SshGuardAction::Allow)
                continue;
            SshGuardMatch gm;
            gm.ruleId = entry.rule.id;
            gm.ruleName = entry.rule.name;
            gm.description = entry.rule.description;
            gm.severity = entry.rule.severity;
            gm.action = act;
            gm.matchedSnippet = match.captured(0).trimmed().left(160);
            gm.lineNumber = i + 1;
            eval.matches.push_back(std::move(gm));
            if (actionPriority(act) > actionPriority(eval.action))
                eval.action = act;
        }
    }

    if (!eval.matches.isEmpty()) {
        const auto &top = eval.matches.first();
        eval.summary = quesail::trText(QStringLiteral("[%1 · %2] %3"))
                           .arg(severityLabel(top.severity), actionLabel(eval.action), top.ruleName);
    }
    return eval;
}

bool SshCommandGuard::loadRulesJson(const QByteArray &jsonBytes, QString *errorOut) {
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(jsonBytes, &err);
    if (err.error != QJsonParseError::NoError || !doc.isArray()) {
        if (errorOut) {
            *errorOut = quesail::trText(QStringLiteral("SSH 高危规则 JSON 格式无效：%1"))
                            .arg(err.errorString());
        }
        return false;
    }
    QVector<SshCommandRule> parsed;
    for (const QJsonValue &val : doc.array()) {
        if (!val.isObject())
            continue;
        const QJsonObject obj = val.toObject();
        const QString pattern = obj.value(QStringLiteral("pattern")).toString();
        if (pattern.trimmed().isEmpty())
            continue;
        QRegularExpression check(pattern);
        if (!check.isValid())
            continue;
        SshCommandRule r;
        r.id = obj.value(QStringLiteral("id")).toString();
        r.name = obj.value(QStringLiteral("name")).toString(r.id);
        r.pattern = pattern;
        r.severity = severityFromKey(obj.value(QStringLiteral("severity")).toString());
        r.caseSensitive = obj.value(QStringLiteral("caseSensitive")).toBool(false);
        r.enabled = obj.value(QStringLiteral("enabled")).toBool(true);
        r.description = obj.value(QStringLiteral("description")).toString();
        if (obj.contains(QStringLiteral("devAction")))
            r.devAction = actionFromKey(obj.value(QStringLiteral("devAction")).toString());
        if (obj.contains(QStringLiteral("testAction")))
            r.testAction = actionFromKey(obj.value(QStringLiteral("testAction")).toString());
        if (obj.contains(QStringLiteral("prodAction")))
            r.prodAction = actionFromKey(obj.value(QStringLiteral("prodAction")).toString());
        parsed.push_back(std::move(r));
    }
    setRules(parsed);
    return true;
}

QByteArray SshCommandGuard::exportRulesJson() const {
    QJsonArray arr;
    for (const auto &r : std::as_const(rules_)) {
        QJsonObject obj{
            {QStringLiteral("id"), r.id},
            {QStringLiteral("name"), r.name},
            {QStringLiteral("pattern"), r.pattern},
            {QStringLiteral("severity"), severityToKey(r.severity)},
            {QStringLiteral("caseSensitive"), r.caseSensitive},
            {QStringLiteral("enabled"), r.enabled},
            {QStringLiteral("description"), r.description},
        };
        if (r.devAction.has_value())
            obj.insert(QStringLiteral("devAction"), actionToKey(*r.devAction));
        if (r.testAction.has_value())
            obj.insert(QStringLiteral("testAction"), actionToKey(*r.testAction));
        if (r.prodAction.has_value())
            obj.insert(QStringLiteral("prodAction"), actionToKey(*r.prodAction));
        arr.append(obj);
    }
    return QJsonDocument(arr).toJson(QJsonDocument::Indented);
}

} // namespace quesail::ui
