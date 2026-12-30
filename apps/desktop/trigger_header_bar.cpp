// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "trigger_header_bar.hpp"
#include "chrome_buttons.hpp"
#include "quesail/i18n.hpp"
#include "quesail/trigger_design.hpp"
#include "select.hpp"
#include "theme_style.hpp"
#include <QCheckBox>
#include <QEvent>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QScopeGuard>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QVBoxLayout>

namespace {

bool isFirebirdKind(quesail::DatabaseKind k) {
    return k == quesail::DatabaseKind::Firebird;
}

QString headerOnlyPreview(const QString &fullDdl) {
    const int asPos = fullDdl.indexOf(QStringLiteral("\nAS\n"), 0, Qt::CaseInsensitive);
    if (asPos > 0)
        return fullDdl.left(asPos).simplified();
    const int endLine = fullDdl.indexOf(QLatin1Char('\n'));
    return (endLine > 0 ? fullDdl.left(endLine) : fullDdl).simplified();
}

} // namespace

TriggerHeaderBar::TriggerHeaderBar(QWidget *parent) : QWidget(parent) {
    setObjectName(QStringLiteral("triggerHeaderBar"));
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    topRow_ = new QWidget(this);
    auto *topLayout = new QHBoxLayout(topRow_);
    topLayout->setContentsMargins(12, 4, 12, 4);
    topLayout->setSpacing(8);

    collapseButton_ = new quesail::ui::Button(quesail::trText(QStringLiteral("触发器属性")),
                                              QStringLiteral("triggerHeaderCollapse"));
    collapseButton_->setCheckable(true);
    collapseButton_->setChecked(true);
    topLayout->addWidget(collapseButton_);

    summaryLabel_ = new QLabel(topRow_);
    summaryLabel_->setObjectName(QStringLiteral("triggerHeaderSummary"));
    summaryLabel_->setTextFormat(Qt::PlainText);
    topLayout->addWidget(summaryLabel_);

    readOnlyLabel_ = new QLabel(topRow_);
    readOnlyLabel_->setObjectName(QStringLiteral("triggerHeaderReadOnly"));
    readOnlyLabel_->setTextFormat(Qt::PlainText);
    readOnlyLabel_->setWordWrap(true);
    topLayout->addWidget(readOnlyLabel_, 1);

    topLayout->addStretch();

    modeToggleButton_ = new quesail::ui::Button(quesail::trText(QStringLiteral("完整 SQL")),
                                                QStringLiteral("triggerHeaderModeToggle"));
    topLayout->addWidget(modeToggleButton_);
    root->addWidget(topRow_);

    formContainer_ = new QWidget(this);
    auto *formRoot = new QVBoxLayout(formContainer_);
    formRoot->setContentsMargins(12, 4, 12, 8);
    formRoot->setSpacing(6);

    auto *grid = new QGridLayout;
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setHorizontalSpacing(10);
    grid->setVerticalSpacing(6);

    scopeLabel_ = new QLabel(quesail::trText(QStringLiteral("作用域")), formContainer_);
    scopeSelect_ = new quesail::ui::Select(formContainer_);
    scopeSelect_->setObjectName(QStringLiteral("triggerScopeSelect"));
    scopeSelect_->addItem(quesail::trText(QStringLiteral("表触发器")), QStringLiteral("table"));
    scopeSelect_->addItem(quesail::trText(QStringLiteral("数据库触发器")), QStringLiteral("database"));
    grid->addWidget(scopeLabel_, 0, 0);
    grid->addWidget(scopeSelect_, 0, 1);

    tableLabel_ = new QLabel(quesail::trText(QStringLiteral("目标表")), formContainer_);
    tableInput_ = new quesail::ui::TextInput(formContainer_);
    tableInput_->setObjectName(QStringLiteral("triggerTableInput"));
    tableInput_->setMinimumWidth(140);
    grid->addWidget(tableLabel_, 0, 2);
    grid->addWidget(tableInput_, 0, 3);

    timingLabel_ = new QLabel(quesail::trText(QStringLiteral("触发时机")), formContainer_);
    timingSelect_ = new quesail::ui::Select(formContainer_);
    timingSelect_->setObjectName(QStringLiteral("triggerTimingSelect"));
    timingSelect_->addItem(QStringLiteral("BEFORE"), QStringLiteral("BEFORE"));
    timingSelect_->addItem(QStringLiteral("AFTER"), QStringLiteral("AFTER"));
    timingSelect_->addItem(QStringLiteral("INSTEAD OF"), QStringLiteral("INSTEAD OF"));
    grid->addWidget(timingLabel_, 0, 4);
    grid->addWidget(timingSelect_, 0, 5);

    eventsLabel_ = new QLabel(quesail::trText(QStringLiteral("事件")), formContainer_);
    grid->addWidget(eventsLabel_, 1, 0);

    tableEventWrap_ = new QWidget(formContainer_);
    auto *eventRow = new QHBoxLayout(tableEventWrap_);
    eventRow->setContentsMargins(0, 0, 0, 0);
    eventRow->setSpacing(10);
    insertCheck_ = new QCheckBox(QStringLiteral("INSERT"), tableEventWrap_);
    updateCheck_ = new QCheckBox(QStringLiteral("UPDATE"), tableEventWrap_);
    deleteCheck_ = new QCheckBox(QStringLiteral("DELETE"), tableEventWrap_);
    truncateCheck_ = new QCheckBox(QStringLiteral("TRUNCATE"), tableEventWrap_);
    eventRow->addWidget(insertCheck_);
    eventRow->addWidget(updateCheck_);
    eventRow->addWidget(deleteCheck_);
    eventRow->addWidget(truncateCheck_);
    eventRow->addStretch();
    grid->addWidget(tableEventWrap_, 1, 1, 1, 3);

    dbEventWrap_ = new QWidget(formContainer_);
    auto *dbEvRow = new QHBoxLayout(dbEventWrap_);
    dbEvRow->setContentsMargins(0, 0, 0, 0);
    dbEventSelect_ = new quesail::ui::Select(dbEventWrap_);
    dbEventSelect_->setObjectName(QStringLiteral("triggerDbEventSelect"));
    for (const QString &ev : QStringList{
             QStringLiteral("ON CONNECT"),
             QStringLiteral("ON DISCONNECT"),
             QStringLiteral("ON TRANSACTION START"),
             QStringLiteral("ON TRANSACTION COMMIT"),
             QStringLiteral("ON TRANSACTION ROLLBACK")}) {
        dbEventSelect_->addItem(ev, ev);
    }
    dbEvRow->addWidget(dbEventSelect_, 1);
    grid->addWidget(dbEventWrap_, 1, 1, 1, 3);

    orientationLabel_ = new QLabel(quesail::trText(QStringLiteral("粒度")), formContainer_);
    orientationSelect_ = new quesail::ui::Select(formContainer_);
    orientationSelect_->setObjectName(QStringLiteral("triggerOrientationSelect"));
    orientationSelect_->addItem(QStringLiteral("FOR EACH ROW"), QStringLiteral("ROW"));
    orientationSelect_->addItem(QStringLiteral("FOR EACH STATEMENT"), QStringLiteral("STATEMENT"));
    grid->addWidget(orientationLabel_, 1, 4);
    grid->addWidget(orientationSelect_, 1, 5);

    positionLabel_ = new QLabel(quesail::trText(QStringLiteral("执行顺序")), formContainer_);
    positionSpin_ = new QSpinBox(formContainer_);
    positionSpin_->setObjectName(QStringLiteral("triggerPositionSpin"));
    positionSpin_->setRange(0, 32767);
    grid->addWidget(positionLabel_, 2, 0);
    grid->addWidget(positionSpin_, 2, 1);

    stateLabel_ = new QLabel(quesail::trText(QStringLiteral("状态")), formContainer_);
    stateSelect_ = new quesail::ui::Select(formContainer_);
    stateSelect_->setObjectName(QStringLiteral("triggerStateSelect"));
    grid->addWidget(stateLabel_, 2, 2);
    grid->addWidget(stateSelect_, 2, 3);

    securityLabel_ = new QLabel(QStringLiteral("SQL SECURITY"), formContainer_);
    securitySelect_ = new quesail::ui::Select(formContainer_);
    securitySelect_->setObjectName(QStringLiteral("triggerSecuritySelect"));
    securitySelect_->addItem(quesail::trText(QStringLiteral("默认")), QString{});
    securitySelect_->addItem(QStringLiteral("DEFINER"), QStringLiteral("DEFINER"));
    securitySelect_->addItem(QStringLiteral("INVOKER"), QStringLiteral("INVOKER"));
    grid->addWidget(securityLabel_, 2, 4);
    grid->addWidget(securitySelect_, 2, 5);

    commentLabel_ = new QLabel(quesail::trText(QStringLiteral("注释")), formContainer_);
    commentInput_ = new quesail::ui::TextInput(formContainer_);
    commentInput_->setObjectName(QStringLiteral("triggerCommentInput"));
    commentInput_->setPlaceholderText(quesail::trText(QStringLiteral("触发器备注说明")));
    grid->addWidget(commentLabel_, 3, 0);
    grid->addWidget(commentInput_, 3, 1, 1, 5);

    grid->setColumnStretch(1, 1);
    grid->setColumnStretch(3, 1);
    grid->setColumnStretch(5, 1);
    formRoot->addLayout(grid);

    previewRow_ = new QWidget(formContainer_);
    auto *previewLayout = new QHBoxLayout(previewRow_);
    previewLayout->setContentsMargins(0, 2, 0, 0);
    previewLabel_ = new QLabel(previewRow_);
    previewLabel_->setObjectName(QStringLiteral("triggerHeaderPreview"));
    previewLabel_->setTextFormat(Qt::PlainText);
    previewLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    previewLabel_->setWordWrap(true);
    previewLayout->addWidget(previewLabel_, 1);
    formRoot->addWidget(previewRow_);

    root->addWidget(formContainer_);

    connect(collapseButton_, &QToolButton::clicked, this, &TriggerHeaderBar::toggleCollapsed);
    connect(modeToggleButton_, &QToolButton::clicked, this, &TriggerHeaderBar::toggleEditorMode);
    connect(scopeSelect_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
        if (syncing_) return;
        applyCapabilitiesVisibility();
        onHeaderControlEdited();
    });
    connect(tableInput_, &QLineEdit::textChanged, this, [this] { onHeaderControlEdited(); });
    connect(timingSelect_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] { onHeaderControlEdited(); });
    connect(insertCheck_, &QCheckBox::toggled, this, [this] { onHeaderControlEdited(); });
    connect(updateCheck_, &QCheckBox::toggled, this, [this] { onHeaderControlEdited(); });
    connect(deleteCheck_, &QCheckBox::toggled, this, [this] { onHeaderControlEdited(); });
    connect(truncateCheck_, &QCheckBox::toggled, this, [this] { onHeaderControlEdited(); });
    connect(dbEventSelect_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] { onHeaderControlEdited(); });
    connect(orientationSelect_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] { onHeaderControlEdited(); });
    connect(positionSpin_, qOverload<int>(&QSpinBox::valueChanged), this, [this] { onHeaderControlEdited(); });
    connect(stateSelect_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
        if (syncing_) return;
        if (caps_.supportsActivationMode)
            activationModeEdited_ = true;
        onHeaderControlEdited();
    });
    connect(securitySelect_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] { onHeaderControlEdited(); });
    connect(commentInput_, &QLineEdit::textChanged, this, [this] {
        if (syncing_) return;
        commentEdited_ = true;
        onHeaderControlEdited();
    });

    applyThemeStyle();
}

void TriggerHeaderBar::setContext(const quesail::ConnectionProfile &profile,
                                  const quesail::SourceDefinition &definition,
                                  bool existing) {
    profile_ = profile;
    existing_ = existing;
    caps_ = quesail::triggerCapabilities(profile.driver, profile.serverVersion);
    triggerName_ = definition.node.object;
    triggerSchema_ = definition.node.schema;
    baselineFullSql_ = definition.sql;
    readOnly_ = definition.creationContext.value(QStringLiteral("readOnlyDefinition")).toBool() ||
                profile.readOnly || profile.http.enabled;
    readOnlyReason_ = definition.creationContext.value(QStringLiteral("readOnlyReason")).toString();
    commentEdited_ = false;
    activationModeEdited_ = false;

    syncing_ = true;
    stateSelect_->clear();
    if (caps_.supportsActiveToggleInHeader) {
        stateSelect_->addItem(QStringLiteral("ACTIVE"), QStringLiteral("ACTIVE"));
        stateSelect_->addItem(QStringLiteral("INACTIVE"), QStringLiteral("INACTIVE"));
    } else if (caps_.supportsActivationMode) {
        stateSelect_->addItem(quesail::trText(QStringLiteral("启用 (ORIGIN)")), QStringLiteral("O"));
        stateSelect_->addItem(quesail::trText(QStringLiteral("禁用 (DISABLED)")), QStringLiteral("D"));
        stateSelect_->addItem(QStringLiteral("ALWAYS"), QStringLiteral("A"));
        stateSelect_->addItem(QStringLiteral("REPLICA"), QStringLiteral("R"));
    }

    const int insteadIdx = timingSelect_->findData(QStringLiteral("INSTEAD OF"));
    if (insteadIdx >= 0 && !caps_.supportsInsteadOf)
        timingSelect_->removeItem(insteadIdx);
    else if (insteadIdx < 0 && caps_.supportsInsteadOf)
        timingSelect_->addItem(QStringLiteral("INSTEAD OF"), QStringLiteral("INSTEAD OF"));
    syncing_ = false;

    quesail::TriggerHeaderSpec parsed;
    const bool ok = quesail::parseTriggerHeader(profile.driver, definition.sql,
                                                definition.creationContext, parsed);
    if (!ok) {
        parsed = quesail::TriggerHeaderSpec{};
        parsed.name = definition.node.object;
        parsed.schema = definition.node.schema;
        parsed.tableName = definition.node.key;
        parsed.tableSchema = definition.creationContext.value(QStringLiteral("tableSchema")).toString();
        parsed.comment = definition.creationContext.value(QStringLiteral("comment")).toString();
        parsed.active = definition.creationContext.value(QStringLiteral("enabled")).toBool(true);
        parsed.activationMode = definition.creationContext.value(QStringLiteral("state")).toString();
        parsed.bodyEditable = false;
    }
    if (parsed.name.isEmpty())
        parsed.name = triggerName_;
    if (parsed.tableName.isEmpty())
        parsed.tableName = definition.node.key;
    if (parsed.readOnly) {
        readOnly_ = true;
        if (readOnlyReason_.isEmpty())
            readOnlyReason_ = parsed.readOnlyReason;
    }

    baselineSpec_ = parsed;
    bodyEditable_ = parsed.bodyEditable && !readOnly_;
    bodyMode_ = caps_.defaultBodyMode && bodyEditable_;
    lastBodyText_ = parsed.body;

    syncControlsFromSpec(baselineSpec_);
    applyCapabilitiesVisibility();
    updatePreview(bodyMode_ ? lastBodyText_ : baselineFullSql_);
}

void TriggerHeaderBar::setTriggerName(const QString &name) {
    if (triggerName_ == name)
        return;
    triggerName_ = name;
    updatePreview(bodyMode_ ? lastBodyText_ : baselineFullSql_);
}

void TriggerHeaderBar::setReadOnly(bool readOnly, const QString &reason) {
    readOnly_ = readOnly;
    if (!reason.isEmpty())
        readOnlyReason_ = reason;
    applyCapabilitiesVisibility();
}

bool TriggerHeaderBar::isHeaderDirty() const {
    if (!caps_.structuredHeader)
        return false;
    if (commentEdited_ && comment() != baselineSpec_.comment)
        return true;
    if (caps_.supportsActivationMode && activationModeEdited_ &&
        activationMode() != baselineSpec_.activationMode) {
        return true;
    }
    if (!bodyMode_ || !bodyEditable_)
        return false;
    const auto cur = currentSpec(lastBodyText_);
    if (cur.scope != baselineSpec_.scope) return true;
    if (cur.tableName != baselineSpec_.tableName) return true;
    if (cur.timing != baselineSpec_.timing) return true;
    if (cur.events != baselineSpec_.events) return true;
    if (cur.orientation != baselineSpec_.orientation) return true;
    if (cur.position != baselineSpec_.position) return true;
    if (cur.active != baselineSpec_.active) return true;
    if (cur.sqlSecurity != baselineSpec_.sqlSecurity) return true;
    return false;
}

QString TriggerHeaderBar::comment() const {
    return commentInput_ ? commentInput_->text() : QString{};
}

QString TriggerHeaderBar::activationMode() const {
    if (!caps_.supportsActivationMode || !stateSelect_)
        return {};
    return stateSelect_->currentData().toString();
}

quesail::TriggerHeaderSpec TriggerHeaderBar::currentSpec(const QString &bodyText) const {
    quesail::TriggerHeaderSpec spec = baselineSpec_;
    spec.name = triggerName_.isEmpty() ? baselineSpec_.name : triggerName_;
    spec.schema = triggerSchema_.isEmpty() ? baselineSpec_.schema : triggerSchema_;
    spec.scope = caps_.supportsDatabaseScope
        ? quesail::triggerScopeFromKey(scopeSelect_->currentData().toString())
        : baselineSpec_.scope;
    spec.tableName = tableInput_->text().trimmed();
    spec.timing = timingSelect_->currentData().toString();
    if (spec.scope == quesail::TriggerScopeKind::Database) {
        spec.events = QStringList{dbEventSelect_->currentData().toString()};
        spec.tableName.clear();
    } else {
        QStringList evs;
        if (insertCheck_->isChecked()) evs.append(QStringLiteral("INSERT"));
        if (updateCheck_->isChecked()) evs.append(QStringLiteral("UPDATE"));
        if (deleteCheck_->isChecked()) evs.append(QStringLiteral("DELETE"));
        if (caps_.supportsTruncateEvent && truncateCheck_->isChecked())
            evs.append(QStringLiteral("TRUNCATE"));
        spec.events = evs;
    }
    if (caps_.supportsOrientation)
        spec.orientation = orientationSelect_->currentData().toString();
    if (caps_.supportsPosition)
        spec.position = positionSpin_->value();
    if (caps_.supportsActiveToggleInHeader)
        spec.active = (stateSelect_->currentData().toString() != QStringLiteral("INACTIVE"));
    if (caps_.supportsActivationMode) {
        spec.activationMode = stateSelect_->currentData().toString();
        spec.active = (spec.activationMode != QStringLiteral("D"));
    }
    if (caps_.supportsSqlSecurity)
        spec.sqlSecurity = quesail::triggerSqlSecurityFromKey(securitySelect_->currentData().toString());
    spec.comment = commentInput_->text();
    spec.body = bodyText;
    spec.bodyEditable = bodyEditable_;
    return spec;
}

QString TriggerHeaderBar::composeFullDdl(const QString &editorText) const {
    if (!bodyMode_ || !bodyEditable_)
        return editorText;
    const auto spec = currentSpec(editorText);
    return quesail::composeTriggerDdl(profile_.driver, spec, existing_, baselineFullSql_);
}

void TriggerHeaderBar::updatePreview(const QString &editorText) {
    if (bodyMode_)
        lastBodyText_ = editorText;
    const QString full = bodyMode_ ? composeFullDdl(editorText) : editorText;
    const QString head = headerOnlyPreview(full);
    if (previewLabel_)
        previewLabel_->setText(quesail::trText(QStringLiteral("生成头部：%1")).arg(head));
    if (summaryLabel_) {
        QString sum;
        if (baselineSpec_.scope == quesail::TriggerScopeKind::Database)
            sum = quesail::trText(QStringLiteral("数据库触发器"));
        else if (baselineSpec_.scope == quesail::TriggerScopeKind::Ddl)
            sum = quesail::trText(QStringLiteral("DDL 触发器"));
        else if (baselineSpec_.scope == quesail::TriggerScopeKind::Schema)
            sum = quesail::trText(QStringLiteral("模式触发器"));
        else
            sum = quesail::trText(QStringLiteral("表触发器"));
        if (!baselineSpec_.events.isEmpty())
            sum += QStringLiteral(" · ") + baselineSpec_.events.join(QStringLiteral(" / "));
        summaryLabel_->setText(sum);
    }
}

void TriggerHeaderBar::syncControlsFromSpec(const quesail::TriggerHeaderSpec &spec) {
    syncing_ = true;
    const QSignalBlocker bScope(scopeSelect_);
    const QSignalBlocker bTable(tableInput_);
    const QSignalBlocker bTiming(timingSelect_);
    const QSignalBlocker bDbEv(dbEventSelect_);
    const QSignalBlocker bOrient(orientationSelect_);
    const QSignalBlocker bPos(positionSpin_);
    const QSignalBlocker bState(stateSelect_);
    const QSignalBlocker bSec(securitySelect_);
    const QSignalBlocker bCom(commentInput_);

    const int sIdx = scopeSelect_->findData(
        spec.scope == quesail::TriggerScopeKind::Database ? QStringLiteral("database")
                                                          : QStringLiteral("table"));
    if (sIdx >= 0) scopeSelect_->setCurrentIndex(sIdx);

    tableInput_->setText(spec.tableName);
    const int tIdx = timingSelect_->findData(spec.timing.isEmpty() ? QStringLiteral("BEFORE") : spec.timing);
    if (tIdx >= 0) timingSelect_->setCurrentIndex(tIdx);

    insertCheck_->setChecked(spec.events.contains(QStringLiteral("INSERT")));
    updateCheck_->setChecked(spec.events.contains(QStringLiteral("UPDATE")));
    deleteCheck_->setChecked(spec.events.contains(QStringLiteral("DELETE")));
    truncateCheck_->setChecked(spec.events.contains(QStringLiteral("TRUNCATE")));

    if (spec.scope == quesail::TriggerScopeKind::Database && !spec.events.isEmpty()) {
        const int dIdx = dbEventSelect_->findData(spec.events.first().toUpper());
        if (dIdx >= 0) dbEventSelect_->setCurrentIndex(dIdx);
    }

    const int oIdx = orientationSelect_->findData(
        spec.orientation.isEmpty() ? QStringLiteral("ROW") : spec.orientation);
    if (oIdx >= 0) orientationSelect_->setCurrentIndex(oIdx);

    positionSpin_->setValue(spec.position);

    if (caps_.supportsActiveToggleInHeader) {
        const int stIdx = stateSelect_->findData(spec.active ? QStringLiteral("ACTIVE") : QStringLiteral("INACTIVE"));
        if (stIdx >= 0) stateSelect_->setCurrentIndex(stIdx);
    } else if (caps_.supportsActivationMode) {
        const QString mode = spec.activationMode.isEmpty()
            ? (spec.active ? QStringLiteral("O") : QStringLiteral("D"))
            : spec.activationMode;
        const int stIdx = stateSelect_->findData(mode);
        if (stIdx >= 0) stateSelect_->setCurrentIndex(stIdx);
    }

    const int secIdx = securitySelect_->findData(quesail::triggerSqlSecurityKey(spec.sqlSecurity));
    if (secIdx >= 0) securitySelect_->setCurrentIndex(secIdx);

    commentInput_->setText(spec.comment);
    syncing_ = false;
}

void TriggerHeaderBar::applyCapabilitiesVisibility() {
    const auto scope = caps_.supportsDatabaseScope
        ? quesail::triggerScopeFromKey(scopeSelect_->currentData().toString())
        : baselineSpec_.scope;
    const bool isDbScope = (scope == quesail::TriggerScopeKind::Database);
    const bool canEditHeader = bodyMode_ && bodyEditable_ && !readOnly_;

    scopeLabel_->setVisible(caps_.supportsDatabaseScope);
    scopeSelect_->setVisible(caps_.supportsDatabaseScope);
    scopeSelect_->setEnabled(canEditHeader && !existing_);

    tableLabel_->setVisible(!isDbScope);
    tableInput_->setVisible(!isDbScope);
    tableInput_->setReadOnly(!canEditHeader || existing_);

    timingLabel_->setVisible(!isDbScope);
    timingSelect_->setVisible(!isDbScope);
    timingSelect_->setEnabled(canEditHeader);

    eventsLabel_->setVisible(true);
    tableEventWrap_->setVisible(!isDbScope);
    dbEventWrap_->setVisible(isDbScope && caps_.supportsDatabaseScope);
    insertCheck_->setEnabled(canEditHeader);
    updateCheck_->setEnabled(canEditHeader);
    deleteCheck_->setEnabled(canEditHeader);
    truncateCheck_->setVisible(caps_.supportsTruncateEvent);
    truncateCheck_->setEnabled(canEditHeader);
    dbEventSelect_->setEnabled(canEditHeader);

    orientationLabel_->setVisible(caps_.supportsOrientation && !isDbScope);
    orientationSelect_->setVisible(caps_.supportsOrientation && !isDbScope);
    orientationSelect_->setEnabled(canEditHeader);

    positionLabel_->setVisible(caps_.supportsPosition);
    positionSpin_->setVisible(caps_.supportsPosition);
    positionSpin_->setEnabled(canEditHeader);

    const bool showState = caps_.supportsActiveToggleInHeader || caps_.supportsActivationMode;
    stateLabel_->setVisible(showState);
    stateSelect_->setVisible(showState);
    stateSelect_->setEnabled(!readOnly_ && (caps_.supportsActivationMode || canEditHeader));

    securityLabel_->setVisible(caps_.supportsSqlSecurity);
    securitySelect_->setVisible(caps_.supportsSqlSecurity);
    securitySelect_->setEnabled(canEditHeader);

    commentLabel_->setVisible(caps_.supportsComment);
    commentInput_->setVisible(caps_.supportsComment);
    commentInput_->setReadOnly(readOnly_);

    previewRow_->setVisible(bodyMode_ && bodyEditable_);
    modeToggleButton_->setVisible(caps_.structuredHeader && bodyEditable_);
    modeToggleButton_->setText(bodyMode_
        ? quesail::trText(QStringLiteral("完整 SQL"))
        : quesail::trText(QStringLiteral("头部与正文分离")));
    modeToggleButton_->setEnabled(!readOnly_ && bodyEditable_);

    readOnlyLabel_->setVisible(readOnly_ && !readOnlyReason_.isEmpty());
    readOnlyLabel_->setText(readOnlyReason_);
    formContainer_->setVisible(!collapsed_);
    collapseButton_->setChecked(!collapsed_);

    if (isFirebirdKind(profile_.driver) && !caps_.supportsMultiEvents) {
        updateCheck_->setEnabled(false);
        deleteCheck_->setEnabled(false);
    }
}

void TriggerHeaderBar::onHeaderControlEdited() {
    if (syncing_)
        return;
    updatePreview(bodyMode_ ? lastBodyText_ : baselineFullSql_);
    emit headerChanged();
}

void TriggerHeaderBar::toggleCollapsed() {
    collapsed_ = !collapsed_;
    formContainer_->setVisible(!collapsed_);
    collapseButton_->setChecked(!collapsed_);
}

void TriggerHeaderBar::toggleEditorMode() {
    if (!bodyEditable_ || readOnly_)
        return;
    if (bodyMode_) {
        const QString full = composeFullDdl(lastBodyText_);
        bodyMode_ = false;
        applyCapabilitiesVisibility();
        emit editorModeSwitched(false, full);
    } else {
        quesail::TriggerHeaderSpec parsed;
        if (quesail::parseTriggerHeader(profile_.driver, baselineFullSql_, QJsonObject{}, parsed) &&
            parsed.bodyEditable) {
            baselineSpec_.timing = parsed.timing;
            baselineSpec_.events = parsed.events;
            baselineSpec_.orientation = parsed.orientation;
            baselineSpec_.position = parsed.position;
            baselineSpec_.active = parsed.active;
            baselineSpec_.sqlSecurity = parsed.sqlSecurity;
            lastBodyText_ = parsed.body;
            syncControlsFromSpec(parsed);
        }
        bodyMode_ = true;
        applyCapabilitiesVisibility();
        updatePreview(lastBodyText_);
        emit editorModeSwitched(true, lastBodyText_);
    }
}

QJsonObject TriggerHeaderBar::sessionState() const {
    return QJsonObject{
        {QStringLiteral("collapsed"), collapsed_},
        {QStringLiteral("bodyMode"), bodyMode_},
        {QStringLiteral("comment"), comment()},
        {QStringLiteral("commentEdited"), commentEdited_},
        {QStringLiteral("activationMode"), activationMode()},
        {QStringLiteral("activationModeEdited"), activationModeEdited_},
    };
}

void TriggerHeaderBar::restoreState(const QJsonObject &state) {
    if (state.isEmpty())
        return;
    collapsed_ = state.value(QStringLiteral("collapsed")).toBool(false);
    if (state.contains(QStringLiteral("bodyMode")) && bodyEditable_)
        bodyMode_ = state.value(QStringLiteral("bodyMode")).toBool(bodyMode_);
    if (state.value(QStringLiteral("commentEdited")).toBool()) {
        const QSignalBlocker block(commentInput_);
        commentInput_->setText(state.value(QStringLiteral("comment")).toString());
        commentEdited_ = true;
    }
    if (caps_.supportsActivationMode && state.value(QStringLiteral("activationModeEdited")).toBool()) {
        const int idx = stateSelect_->findData(state.value(QStringLiteral("activationMode")).toString());
        if (idx >= 0) {
            const QSignalBlocker block(stateSelect_);
            stateSelect_->setCurrentIndex(idx);
            activationModeEdited_ = true;
        }
    }
    applyCapabilitiesVisibility();
}

void TriggerHeaderBar::applyThemeStyle() {
    if (applyingThemeStyle_)
        return;
    const auto &c = quesail::activeThemeSpec().colors;
    const QString css = QStringLiteral(
        "#triggerHeaderBar { background: %1; border-bottom: 1px solid %2; }"
        "#triggerHeaderSummary { color: %3; font-size: 12px; }"
        "#triggerHeaderReadOnly { color: %4; font-size: 12px; }"
        "#triggerHeaderPreview { color: %3; font-size: 11px; }")
        .arg(c.bgSurface, c.border, c.textSecondary, c.warning);
    if (styleSheet() == css)
        return;
    applyingThemeStyle_ = true;
    const auto reset = qScopeGuard([this] { applyingThemeStyle_ = false; });
    setStyleSheet(css);
}

void TriggerHeaderBar::changeEvent(QEvent *event) {
    QWidget::changeEvent(event);
    if (!applyingThemeStyle_ && event &&
        (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange)) {
        applyThemeStyle();
    }
}
