// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include <QtTest>

#include "editor_vim_mode.hpp"
#include "quesail/keymap_presets.hpp"
#include "ssh_pane_advanced_ops.hpp"
#include "../src/core/ssh_zmodem.hpp"

#include <QApplication>
#include <QBuffer>
#include <QJsonDocument>
#include <QKeyEvent>
#include <QPlainTextEdit>
#include <QTextCursor>

namespace {

void sendKey(QPlainTextEdit *editor,
             Qt::Key key,
             const QString &text = {},
             Qt::KeyboardModifiers mods = Qt::NoModifier) {
    QKeyEvent press(QEvent::KeyPress, key, mods, text);
    QCoreApplication::sendEvent(editor, &press);
    QKeyEvent release(QEvent::KeyRelease, key, mods, text);
    QCoreApplication::sendEvent(editor, &release);
}

void sendChars(QPlainTextEdit *editor, const QString &chars) {
    for (int i = 0; i < int(chars.size()); ++i) {
        const QChar ch = chars.at(i);
        const Qt::Key key = static_cast<Qt::Key>(ch.toUpper().unicode());
        sendKey(editor, key, QString(ch));
    }
}

} // namespace

class EditorVimAndZmodemTest final : public QObject {
    Q_OBJECT

private slots:
    void dbeaverKeymapPresetRoundTripAndNoConflicts() {
        QCOMPARE(quesail::keymapPresetKey(quesail::KeymapPreset::DBeaver), QStringLiteral("dbeaver"));
        QCOMPARE(quesail::keymapPresetFromKey(QStringLiteral("dbeaver")), quesail::KeymapPreset::DBeaver);
        QCOMPARE(quesail::keymapPresetLabel(quesail::KeymapPreset::DBeaver), QStringLiteral("DBeaver"));

        const auto profile = quesail::builtinKeymapProfile(quesail::KeymapPreset::DBeaver);
        QCOMPARE(profile.preset, quesail::KeymapPreset::DBeaver);
        QVERIFY(quesail::findShortcutConflicts(profile).isEmpty());

        auto findSeq = [&](const QString &actionId) {
            for (const auto &b : profile.bindings) {
                if (b.actionId == actionId)
                    return b.sequence;
            }
            return QString();
        };

        QCOMPARE(findSeq(QStringLiteral("runQuery")), QStringLiteral("Alt+X"));
        QCOMPARE(findSeq(QStringLiteral("runStatement")), QStringLiteral("Ctrl+Return"));
        QCOMPARE(findSeq(QStringLiteral("formatSql")), QStringLiteral("Ctrl+Shift+F"));
        QCOMPARE(findSeq(QStringLiteral("manualComplete")), QStringLiteral("Ctrl+Space"));
        QCOMPARE(findSeq(QStringLiteral("openObject")), QStringLiteral("F4"));

        const QJsonObject json = quesail::keymapProfileToJson(profile);
        const auto restored = quesail::keymapProfileFromJson(json);
        QCOMPARE(restored.preset, quesail::KeymapPreset::DBeaver);
        QCOMPARE(restored.bindings.size(), profile.bindings.size());
        QVERIFY(quesail::findShortcutConflicts(restored).isEmpty());
        for (int i = 0; i < int(profile.bindings.size()); ++i) {
            QCOMPARE(restored.bindings.at(i).actionId, profile.bindings.at(i).actionId);
            QCOMPARE(restored.bindings.at(i).sequence, profile.bindings.at(i).sequence);
        }
    }

    void vimControllerNormalInsertVisualAndCountOps() {
        QPlainTextEdit editor;
        editor.setPlainText(QStringLiteral("line1\nline2\nline3\nline4"));
        QTextCursor start = editor.textCursor();
        start.movePosition(QTextCursor::Start);
        editor.setTextCursor(start);

        auto *vim = quesail::ui::EditorVimController::attachOrUpdate(&editor, true);
        QVERIFY(vim != nullptr);
        QCOMPARE(vim->mode(), quesail::ui::EditorVimController::Mode::Normal);
        QCOMPARE(vim->modeLabel(), QStringLiteral("NORMAL"));

        QString lastMode;
        QObject::connect(vim, &quesail::ui::EditorVimController::modeChanged, &editor,
                         [&lastMode](const QString &label) { lastMode = label; });

        // Count motion: 2j lands on line3 (block 2).
        sendChars(&editor, QStringLiteral("2j"));
        QCOMPARE(editor.textCursor().blockNumber(), 2);

        // gg goes to line 1, G goes to last line.
        sendChars(&editor, QStringLiteral("gg"));
        QCOMPARE(editor.textCursor().blockNumber(), 0);
        sendChars(&editor, QStringLiteral("G"));
        QCOMPARE(editor.textCursor().blockNumber(), 3);

        // gg then yy then p duplicates line1 right below line1.
        sendChars(&editor, QStringLiteral("ggyyp"));
        QCOMPARE(editor.toPlainText(), QStringLiteral("line1\nline1\nline2\nline3\nline4"));

        // dd deletes duplicated line1, leaving cursor on line2; gg moves back to line1.
        sendChars(&editor, QStringLiteral("dd"));
        QCOMPARE(editor.toPlainText(), QStringLiteral("line1\nline2\nline3\nline4"));
        QCOMPARE(editor.textCursor().blockNumber(), 1);
        sendChars(&editor, QStringLiteral("gg"));

        // Insert mode typing and Escape back to Normal.
        sendChars(&editor, QStringLiteral("i"));
        QCOMPARE(vim->mode(), quesail::ui::EditorVimController::Mode::Insert);
        QCOMPARE(lastMode, QStringLiteral("INSERT"));
        sendChars(&editor, QStringLiteral("X"));
        sendKey(&editor, Qt::Key_Escape);
        QCOMPARE(vim->mode(), quesail::ui::EditorVimController::Mode::Normal);
        QVERIFY(editor.toPlainText().startsWith(QStringLiteral("Xline1")));

        // Undo restores original text.
        sendChars(&editor, QStringLiteral("u"));
        QCOMPARE(editor.toPlainText(), QStringLiteral("line1\nline2\nline3\nline4"));

        // Visual selection + delete.
        sendChars(&editor, QStringLiteral("gg0vll"));
        QCOMPARE(vim->mode(), quesail::ui::EditorVimController::Mode::Visual);
        QVERIFY(editor.textCursor().hasSelection());
        sendChars(&editor, QStringLiteral("d"));
        QCOMPARE(vim->mode(), quesail::ui::EditorVimController::Mode::Normal);
        QVERIFY(editor.toPlainText().startsWith(QStringLiteral("ne1\n") ) ||
                editor.toPlainText().startsWith(QStringLiteral("e1\n")));

        // Search '/' emits searchRequested.
        int searchCount = 0;
        QObject::connect(vim, &quesail::ui::EditorVimController::searchRequested, &editor,
                         [&searchCount] { ++searchCount; });
        sendChars(&editor, QStringLiteral("/"));
        QCOMPARE(searchCount, 1);
    }

    void zmodemTriggerDetectionAndAbort() {
        QCOMPARE(quesail::detectZmodemTrigger(QByteArrayLiteral("rz\r**\x18" "B00000000000000\r\n")),
                 quesail::ZmodemTrigger::ReceiveFromRemote);
        QCOMPARE(quesail::detectZmodemTrigger(QByteArrayLiteral("**\x18" "B0100000023be50\r\n")),
                 quesail::ZmodemTrigger::SendToRemote);
        QCOMPARE(quesail::detectZmodemTrigger(QByteArrayLiteral("\x18\x18\x18\x18\x18")),
                 quesail::ZmodemTrigger::Abort);
        QCOMPARE(quesail::detectZmodemTrigger(QByteArrayLiteral("normal terminal output")),
                 quesail::ZmodemTrigger::None);

        const QByteArray abortSeq = quesail::zmodemAbortSequence();
        QVERIFY(abortSeq.count('\x18') >= 5);
        QVERIFY(abortSeq.count('\x08') >= 5);
    }

    void zmodemLoopbackBinaryPayloadWithZdleSpecialBytes() {
        QByteArray payload;
        // Include all ZDLE-sensitive bytes multiple times.
        const QByteArray specials("\x18\x11\x13\x0d\x8d\x91\x93\x10\x90\x00\xff", 11);
        for (int i = 0; i < 600; ++i)
            payload.append(specials);
        // Append deterministic pseudo-random bytes covering full 0..255 spectrum.
        for (int i = 0; i < 2048; ++i)
            payload.append(char((i * 37 + 13) & 0xFF));

        quesail::SshZmodemSession sender;
        quesail::SshZmodemSession receiver;

        QByteArray receivedBytes;
        QString receivedName;
        bool senderDone = false;
        bool receiverDone = false;
        int progressCalls = 0;

        sender.sendBytes = [&receiver](const QByteArray &bytes) { receiver.feed(bytes); };
        receiver.sendBytes = [&sender](const QByteArray &bytes) { sender.feed(bytes); };

        receiver.onFileStarted = [&receivedName](const QString &name, qint64) { receivedName = name; };
        receiver.onFileChunk = [&receivedBytes](const QByteArray &chunk) {
            receivedBytes.append(chunk);
            return true;
        };
        receiver.onProgress = [&progressCalls](qint64, qint64) { ++progressCalls; };
        receiver.onCompleted = [&receiverDone] { receiverDone = true; };
        sender.onCompleted = [&senderDone] { senderDone = true; };

        QVERIFY(sender.startSend(QStringLiteral("special-bytes.bin"), payload));
        receiver.startReceive();

        QVERIFY(senderDone);
        QVERIFY(receiverDone);
        QCOMPARE(sender.state(), quesail::ZmodemState::Completed);
        QCOMPARE(receiver.state(), quesail::ZmodemState::Completed);
        QCOMPARE(receivedName, QStringLiteral("special-bytes.bin"));
        QCOMPARE(receivedBytes.size(), payload.size());
        QCOMPARE(receivedBytes, payload);
        QVERIFY(progressCalls > 0);
    }

    void zmodemCanAbortStopsTransfer() {
        quesail::SshZmodemSession receiver;
        QString err;
        receiver.onError = [&err](const QString &msg) { err = msg; };
        receiver.startReceive();
        QCOMPARE(receiver.state(), quesail::ZmodemState::WaitingForHeader);
        receiver.feed(QByteArray(5, '\x18'));
        QCOMPARE(receiver.state(), quesail::ZmodemState::Aborted);
        QVERIFY(receiver.isFinished());
        QVERIFY(!err.isEmpty());
    }

    void remoteCompletionAndBounded64KRelay() {
        const auto gitProbe = quesail::ui::detectRemoteCompletionCommand(QStringLiteral("git checkout fea"));
        QVERIFY(gitProbe.has_value());
        QCOMPARE(gitProbe->kind, QStringLiteral("git-branch"));
        QCOMPARE(gitProbe->prefix, QStringLiteral("fea"));
        const QStringList branches = quesail::ui::parseRemoteCompletionOutput(
            gitProbe->kind, QStringLiteral("main\nfeature/vim\nfeature/zmodem\n"), gitProbe->prefix);
        QCOMPARE(branches, (QStringList{QStringLiteral("feature/vim"), QStringLiteral("feature/zmodem")}));

        const auto dockerProbe = quesail::ui::detectRemoteCompletionCommand(QStringLiteral("docker logs "));
        QVERIFY(dockerProbe.has_value());
        QCOMPARE(dockerProbe->kind, QStringLiteral("docker-container"));

        const auto sysProbe = quesail::ui::detectRemoteCompletionCommand(QStringLiteral("systemctl restart ng"));
        QVERIFY(sysProbe.has_value());
        QCOMPARE(sysProbe->kind, QStringLiteral("systemctl-service"));
        const QStringList svcs = quesail::ui::parseRemoteCompletionOutput(
            sysProbe->kind,
            QStringLiteral("nginx.service loaded active running nginx\nsshd.service loaded active running ssh\n"),
            sysProbe->prefix);
        QCOMPARE(svcs, (QStringList{QStringLiteral("nginx.service")}));

        QVERIFY(!quesail::ui::detectRemoteCompletionCommand(QStringLiteral("ls -la ")).has_value());

        QByteArray sourceData(200 * 1024, 'A');
        for (int i = 0; i < int(sourceData.size()); i += 1024)
            sourceData[i] = char(i & 0x7F);
        QBuffer in(&sourceData);
        in.open(QIODevice::ReadOnly);
        QByteArray outData;
        QBuffer out(&outData);
        out.open(QIODevice::WriteOnly);
        qint64 lastProgress = 0;
        const qint64 copied = quesail::ui::copyBounded64K(
            in, out, quesail::cancellation(), [&lastProgress](qint64 n) { lastProgress = n; });
        QCOMPARE(copied, qint64(sourceData.size()));
        QCOMPARE(lastProgress, qint64(sourceData.size()));
        QCOMPARE(outData, sourceData);
    }
};

QTEST_MAIN(EditorVimAndZmodemTest)
#include "editor_vim_and_zmodem_test.moc"
