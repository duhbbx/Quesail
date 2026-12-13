#pragma once

#include "components.hpp"

#include <QList>
#include <QString>

#include <array>
#include <optional>

class QEvent;
class QLabel;
class QListWidget;
class QObject;
class QShowEvent;

namespace quesail {

enum class QuickJumpKind {
    Tab,
    Connection,
    Table,
    View,
    Routine
};

struct QuickJumpEntry {
    QuickJumpKind kind = QuickJumpKind::Table;
    QString id;
    QString title;
    QString subtitle;
    QString connectionId;
    QString schema;
    QString objectName;
    int tabIndex = -1;
};

class QuickJumpDialog final : public quesail::ui::Dialog {
    Q_OBJECT

public:
    explicit QuickJumpDialog(const QList<QuickJumpEntry> &entries, QWidget *parent = nullptr);
    ~QuickJumpDialog() override;

    std::optional<QuickJumpEntry> selectedEntry() const;
    void setQueryForTest(const QString &query);
    void setKindEnabled(QuickJumpKind kind, bool enabled);
    bool isKindEnabled(QuickJumpKind kind) const;
    int visibleMatchCount() const;
    QString query() const;

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void showEvent(QShowEvent *event) override;

private:
    static constexpr int kKindCount = 5;
    static constexpr int kMaxVisibleMatches = 200;

    static int kindIndex(QuickJumpKind kind);

    void onScopeAllClicked();
    void onScopeKindClicked(QuickJumpKind kind);
    void syncScopeButtons();
    void refreshResults();
    void moveSelection(int delta);
    void acceptCurrentSelection();
    void updateActionStates();

    QList<QuickJumpEntry> entries_;
    std::array<bool, kKindCount> enabledKinds_{};

    quesail::ui::TextInput *searchInput_ = nullptr;
    quesail::ui::Button *allScopeButton_ = nullptr;
    std::array<quesail::ui::Button *, kKindCount> scopeButtons_{};
    QLabel *statusLabel_ = nullptr;
    QListWidget *resultList_ = nullptr;
    QLabel *hintLabel_ = nullptr;
    quesail::ui::PushButton *jumpButton_ = nullptr;
    quesail::ui::PushButton *closeButton_ = nullptr;
};

} // namespace quesail
