#pragma once

#include "components.hpp"

#include <QAction>
#include <QList>
#include <QPointer>
#include <QSet>
#include <QString>

#include <array>
#include <functional>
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
    Routine,
    Action,
    History,
    Snippet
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
    // Unified Command Palette extensions (defaulted for aggregate initialization compatibility)
    QString sqlText;
    QString shortcutText;
    QPointer<QAction> action;
    std::function<void()> callback;
};

class QuickJumpDialog final : public quesail::ui::Dialog {
    Q_OBJECT

public:
    explicit QuickJumpDialog(const QList<QuickJumpEntry> &entries, QWidget *parent = nullptr);
    ~QuickJumpDialog() override;

    static QList<QuickJumpEntry> collectRegisteredCommandEntries(QWidget *rootWindow,
                                                                 QSet<QString> *claimedActionNames = nullptr);
    static QList<QuickJumpEntry> collectMenuActionEntries(QWidget *rootWindow);
    static QList<QuickJumpEntry> collectHistoryEntries(const QString &historyDbPath, int limit = 60);
    static QList<QuickJumpEntry> collectSnippetEntries(const QString &localStoreFilePath, int limit = 100);

    void addEntries(const QList<QuickJumpEntry> &extraEntries);
    std::optional<QuickJumpEntry> selectedEntry() const;
    void setQueryForTest(const QString &query);
    void setKindEnabled(QuickJumpKind kind, bool enabled);
    bool isKindEnabled(QuickJumpKind kind) const;
    int visibleMatchCount() const;
    QString query() const;

signals:
    void sqlEntryActivated(const QString &sql, const quesail::QuickJumpEntry &entry);

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void showEvent(QShowEvent *event) override;

private:
    static constexpr int kKindCount = 8;
    static constexpr int kMaxVisibleMatches = 200;

    static int kindIndex(QuickJumpKind kind);

    void populateUnifiedPaletteSources(QWidget *parentWidget);
    void onScopeAllClicked();
    void onScopeKindClicked(QuickJumpKind kind);
    void syncScopeButtons();
    void refreshResults();
    void moveSelection(int delta);
    void acceptCurrentSelection();
    void dispatchActivatedEntry(const QuickJumpEntry &entry);
    void updateActionStates();
    void applyPaletteTheme();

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
