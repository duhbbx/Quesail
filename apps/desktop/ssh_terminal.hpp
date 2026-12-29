#pragma once

#include "ssh_command_guard.hpp"
#include "ssh_terminal_themes.hpp"
#include "../../src/core/ssh_zmodem.hpp"

#include <QElapsedTimer>
#include <QPlainTextEdit>
#include <QTimer>
#include <functional>
#include <memory>

enum class SshCursorStyle;

class SshTerminal final : public QPlainTextEdit {
public:
    explicit SshTerminal(QWidget* parent);
    ~SshTerminal() override;
    std::function<void(int, int)> resized;
    std::function<void()> searchRequested;
    std::function<void(const QString &host, const QString &path)> directoryReported;
    std::function<bool(const quesail::ui::SshGuardEvaluation &eval, const QString &command)> confirmGuardedCommand;
    std::function<void(const quesail::ui::SshGuardEvaluation &eval, const QString &command)> commandGuardNoticed;
    std::function<void(quesail::ZmodemTrigger trigger, const QByteArray &initialBytes)> zmodemTriggered;
    std::function<void(const QByteArray &bytes)> zmodemDataReceived;

    void setZmodemActive(bool active);
    bool isZmodemActive() const { return zmodemActive_; }

    QSize cells() const;
    void output(const QByteArray &bytes);
    void reset();
    void setSender(std::function<void(QByteArray)> send);
    bool insertCommand(const QString &, bool execute);
    void setCursorAppearance(SshCursorStyle, bool blinking);
    void setSearch(QString text, bool regularExpression, bool caseSensitive);
    int findNext(bool backwards = false);
    QVariant inputMethodQuery(Qt::InputMethodQuery) const override;

    void setTerminalTheme(const QString &themeId);
    QString terminalThemeId() const { return terminalTheme_.id; }

    void setSemanticHighlightPreset(const QString &presetId);
    QString semanticHighlightPreset() const { return semanticPresetId_; }
    void setCustomSemanticRules(const QVector<quesail::ui::SshSemanticHighlightRule> &rules);

    void setCommandGuard(std::shared_ptr<quesail::ui::SshCommandGuard> guard);
    void setSshEnvironment(quesail::SshEnvironment env);
    quesail::SshEnvironment sshEnvironment() const { return sshEnvironment_; }
    bool isAlternateScreenActive() const;

protected:
    bool event(QEvent*) override;
    void paintEvent(QPaintEvent*) override;
    void resizeEvent(QResizeEvent*) override;
    void showEvent(QShowEvent*) override;
    void focusInEvent(QFocusEvent*) override;
    void focusOutEvent(QFocusEvent*) override;
    void keyPressEvent(QKeyEvent*) override;
    void inputMethodEvent(QInputMethodEvent*) override;
    void contextMenuEvent(QContextMenuEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void wheelEvent(QWheelEvent*) override;

private:
    class Emulator;
    std::unique_ptr<Emulator> emulator_;
    void applyTerminalAppearance();
    void syncTerminalSize();
    void pasteText();
    void pasteBytes(const QByteArray &);
    void restartBlink();
    void updateHighlights();
    void updateSemanticHighlights();
    void scheduleSemanticHighlights(int delayMs = quesail::ui::kSshSemanticDebounceMs);
    void applyTerminalTheme();
    void applyCombinedExtraSelections();
    bool checkCommandAllowed(const QString &command);
    void render();
    bool sendMouse(QMouseEvent*, bool pressed);

    QTextCursor position_;
    bool cursorOn_ = true, searchRegex_ = false, searchCase_ = false;
    QString searchText_;
    QString preedit_;
    int preeditCursor_ = 0;
    SshCursorStyle cursorStyle_{};
    bool blinkEnabled_ = true;
    QList<QTextEdit::ExtraSelection> matches_;
    QList<QTextEdit::ExtraSelection> semanticSelections_;
    QTimer blink_, highlightTimer_, semanticTimer_;
    std::function<void(QByteArray)> send_;

    quesail::ui::SshTerminalThemeSpec terminalTheme_;
    QString semanticPresetId_;
    QVector<quesail::ui::SshSemanticHighlightRule> customSemanticRules_;
    QVector<quesail::ui::CompiledSshSemanticRule> compiledSemanticRules_;
    QElapsedTimer burstTimer_;
    qint64 burstBytes_ = 0;

    std::shared_ptr<quesail::ui::SshCommandGuard> commandGuard_;
    quesail::SshEnvironment sshEnvironment_ = quesail::SshEnvironment::Inherit;
    QString pendingInputLine_;
    bool usedHistoryOrTab_ = false;
    bool zmodemActive_ = false;
    QByteArray zmodemDetectTail_;
};
