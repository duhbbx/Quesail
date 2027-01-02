#include "ui_test.hpp"
#include "quesail/generation_configuration.hpp"
#include "tablespace_pane.hpp"

#include <QAbstractItemDelegate>
#include <QImage>
#include <QPainter>
#include <QStyle>
#include <QStyleOptionViewItem>

void UiTest::checkDialogAfterMouseRelease(QWidget* target,const QPoint& point,const QString& identity) {
    int opened = 0;
    QTimer closeDialog;
    connect(&closeDialog,&QTimer::timeout,target,[&] {
        for (auto* dialog : target->window()->findChildren<QDialog*>()) {
            if (dialog->isVisible() && (dialog->objectName() == identity || dialog->windowTitle() == identity)) {
                ++opened;
                dialog->reject();
                break;
            }
        }
    });
    closeDialog.start(5);
    QTest::mouseClick(target,Qt::LeftButton,Qt::NoModifier,point);
    QTest::mouseDClick(target,Qt::LeftButton,Qt::NoModifier,point);
    QTest::qWait(25);
    const auto prematurelyOpened = opened;
    QTest::mouseRelease(target,Qt::LeftButton,Qt::NoModifier,point);
    QCOMPARE(prematurelyOpened,0);
    QTRY_COMPARE(opened,1);
    QVERIFY(!QApplication::activeModalWidget());
}

void UiTest::startupDoesNotCreateExampleConnection() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    quesail::removeRetiredDemo(directory.path());
    MainWindow window(directory.path());
    const auto *tree = window.findChild<QTreeWidget*>("connectionTree");
    const auto *pane = window.findChild<QueryPane*>();
    QVERIFY(tree && pane);
    QCOMPARE(tree->topLevelItemCount(), 0);
    QVERIFY(pane->profileId.isEmpty());
    QCOMPARE(window.findChild<quesail::QueryService*>()->sessionCount(), 0);
    QVERIFY(!QFileInfo::exists(directory.filePath("harbor-demo.db")));
    QVERIFY(quesail::ProfileStore(quesail::localStorePath(directory.path())).load().isEmpty());
}

void UiTest::retiredConnectionKeepsSqlDraftAndUnrecognizedDatabaseFile() {
    using namespace quesail;
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto storePath = localStorePath(directory.path());
    ConnectionProfile retired;
    retired.id = "harbor-demo";
    retired.name = "Legacy sample";
    retired.database = directory.filePath("harbor-demo.db");
    QFile legacyFile(retired.database);
    QVERIFY(legacyFile.open(QIODevice::WriteOnly));
    const QByteArray contents("preserved legacy database file");
    QCOMPARE(legacyFile.write(contents), contents.size());
    legacyFile.close();
    auto retained = retired;
    retained.id = "user-sqlite";
    retained.name = "User connection";
    ProfileStore(storePath).save({retired, retained});
    const QString sql = "SELECT 'saved query draft';";
    const QJsonArray tabs{
        QJsonObject{{"kind", "data"}, {"profileId", retired.id}, {"object", "orders"}},
        QJsonObject{{"kind", "query"}, {"profileId", retired.id}, {"sql", sql},
                    {"schema", "main"}, {"file", QJsonObject{{"modified", true}}}}};
    LocalStore(storePath).putDocument("workspace-session", QJsonDocument(QJsonObject{
        {"queries", tabs}, {"active", 1}}).toJson(QJsonDocument::Compact));
    removeRetiredDemo(directory.path());
    const auto savedProfiles = QJsonDocument::fromJson(*LocalStore(storePath).document("connections"))
                                  .object()["connections"].toArray();
    QCOMPARE(savedProfiles.size(), 1);
    QCOMPARE(savedProfiles.first().toObject()["id"].toString(), retained.id);
    {
        MainWindow window(directory.path());
        const auto *tree = window.findChild<QTreeWidget*>("connectionTree");
        auto *workspace = window.findChild<QTabWidget*>("queryTabs");
        QVERIFY(tree && workspace);
        QCOMPARE(tree->topLevelItemCount(), 1);
        QCOMPARE(tree->topLevelItem(0)->data(0, Qt::UserRole).toString(), retained.id);
        QCOMPARE(workspace->count(), 1);
        const auto *pane = qobject_cast<QueryPane*>(workspace->currentWidget());
        QVERIFY(pane && pane->profileId.isEmpty() && pane->schema.isEmpty());
        QCOMPARE(pane->editor->toPlainText(), sql);
        QVERIFY(pane->dirty());
        QVERIFY(window.close());
    }
    MainWindow restored(directory.path());
    QVERIFY(restored.restoredSession());
    const auto *pane = restored.findChild<QueryPane*>();
    QVERIFY(pane && pane->profileId.isEmpty());
    QCOMPARE(pane->editor->toPlainText(), sql);
    ProfileStore(storePath).save({});
    removeRetiredDemo(directory.path());
    QVERIFY(legacyFile.open(QIODevice::ReadOnly));
    QCOMPARE(legacyFile.readAll(), contents);
}

void UiTest::aiDraftKeepsTheRequestConnection() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    quesail::ConnectionProfile first;
    first.id = "ai-fixture-first";
    first.name = "First fixture";
    first.database = quesail::test::sqliteFixture(directory.path());
    auto second = first;
    second.id = "ai-fixture-second";
    second.name = "Second fixture";
    quesail::ProfileStore(quesail::localStorePath(directory.path())).save({first, second});

    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost));
    QPointer<QTcpSocket> request;
    QByteArray received;
    connect(&server, &QTcpServer::newConnection, this, [&] {
        request = server.nextPendingConnection();
        connect(request, &QTcpSocket::readyRead, &server, [&] { received += request->readAll(); });
    });

    QSettings settings;
    const auto oldEndpoint = settings.value("ai/endpoint");
    const auto oldModel = settings.value("ai/model");
    const auto restore = qScopeGuard([&] {
        if (oldEndpoint.isValid()) settings.setValue("ai/endpoint", oldEndpoint);
        else settings.remove("ai/endpoint");
        if (oldModel.isValid()) settings.setValue("ai/model", oldModel);
        else settings.remove("ai/model");
    });
    settings.setValue("ai/endpoint", QString("http://127.0.0.1:%1/v1").arg(server.serverPort()));
    settings.setValue("ai/model", "fixture");

    MainWindow window(directory.path(), nullptr, nullptr, false);
    window.resize(1250, 810);
    window.show();
    auto *tabs = window.findChild<QTabWidget *>("queryTabs");
    auto *original = qobject_cast<QueryPane *>(tabs->currentWidget());
    QVERIFY(original);
    original->profileId = first.id;
    original->database = first.database;
    original->editor->setPlainText("SELECT id FROM customers;");
    original->editor->selectAll();

    auto *action = window.findChild<QAction *>("menuAiAssistant");
    QVERIFY(action);
    action->trigger();
    auto *assistant = window.findChild<AiAssistant *>("aiAssistant");
    QVERIFY(assistant && assistant->isVisible());
    auto *sidebar = window.findChild<QSplitter *>("aiWorkspaceSplitter");
    auto *mode = assistant->findChild<QComboBox *>("aiMode");
    auto *model = assistant->findChild<QComboBox *>("aiActiveModel");
    auto *send = assistant->findChild<QPushButton *>("aiSend");
    auto *expand = assistant->findChild<QPushButton *>("aiExpandConversation");
    QVERIFY(sidebar && mode && model && send && expand);
    QCOMPARE(sidebar->widget(1), static_cast<QWidget *>(assistant));
    sidebar->setSizes({580, 330});
    QCoreApplication::processEvents();
    auto *toolbar = window.findChild<QWidget *>("globalToolbar");
    QVERIFY(toolbar);
    QCOMPARE(assistant->mapTo(&window, QPoint()).y(), tabs->mapTo(&window, QPoint()).y());
    QCOMPARE(mode->geometry().center().y(), model->geometry().center().y());
    QCOMPARE(model->geometry().center().y(), send->geometry().center().y());
    mode->showPopup();
    auto *operationMenu = mode->findChild<QFrame *>("aiOperationPopup");
    auto *operations = mode->findChild<QListWidget *>("aiOperationOptions");
    auto *agentTab = mode->findChild<QPushButton *>("aiOperationAgent");
    QVERIFY(operationMenu && operationMenu->isVisible() && operations && agentTab);
    QCOMPARE(operations->findItems("生成样例", Qt::MatchExactly).size(), 1);
    QCOMPARE(mode->currentData().toString(), QString("ask"));
    QTest::keyClick(operations, Qt::Key_Right);
    QTRY_VERIFY(agentTab->isChecked());
    QCOMPARE(mode->currentData().toString(), QString("ask"));
    const auto drafts = operations->findItems("生成 SQL 草稿", Qt::MatchExactly);
    QCOMPARE(drafts.size(), 1);
    QCOMPARE(operations->findItems("直接执行 SQL", Qt::MatchExactly).size(), 1);
    if (const auto path = qEnvironmentVariable("QUESAIL_AI_PREFERENCES_CAPTURE"); !path.isEmpty())
        QVERIFY(operationMenu->grab().save(QDir(path).filePath("ai-operation-agent.png")));
    operations->setCurrentItem(drafts.front());
    QTest::keyClick(operations, Qt::Key_Return);
    QTRY_VERIFY(!operationMenu->isVisible());
    QCOMPARE(mode->currentData().toString(), QString("agent/draft"));
    mode->showPopup();
    QVERIFY(agentTab->isChecked());
    QTest::keyClick(operations, Qt::Key_Left);
    QTRY_VERIFY(mode->findChild<QPushButton *>("aiOperationAsk")->isChecked());
    if (const auto path = qEnvironmentVariable("QUESAIL_AI_PREFERENCES_CAPTURE"); !path.isEmpty())
        QVERIFY(operationMenu->grab().save(QDir(path).filePath("ai-operation-ask.png")));
    QTest::keyClick(operations, Qt::Key_Escape);
    QTRY_VERIFY(!operationMenu->isVisible());
    QCOMPARE(mode->currentData().toString(), QString("agent/draft"));
    expand->click();
    QVERIFY(sidebar->widget(0)->isHidden());
    expand->click();
    QVERIFY(sidebar->widget(0)->isVisible());
    action->trigger();
    QVERIFY(assistant->isHidden());
    action->trigger();
    QVERIFY(assistant->isVisible());
    auto *question = assistant->findChild<QPlainTextEdit *>("aiQuestion");
    auto *composerSplit = assistant->findChild<QSplitter *>("aiComposerSplit");
    QVERIFY(question && composerSplit && composerSplit->orientation() == Qt::Vertical);
    auto *grip = composerSplit->handle(1);
    const auto startingHeight = question->height();
    QVERIFY(startingHeight >= 44 && startingHeight < 110);
    question->setPlainText("待发送草稿");
    const auto center = grip->rect().center();
    QTest::mousePress(grip, Qt::LeftButton, Qt::NoModifier, center);
    QTest::mouseMove(grip, center - QPoint(0, 64));
    QTest::mouseRelease(grip, Qt::LeftButton, Qt::NoModifier, center);
    QTRY_VERIFY(question->height() > startingHeight);
    QCOMPARE(question->toPlainText(), QString("待发送草稿"));
    const auto grownHeight = question->height();
    QApplication::setActiveWindow(&window);
    grip->setFocus();
    QTest::keyClick(grip, Qt::Key_Down);
    QTRY_VERIFY(question->height() < grownHeight);
    QVERIFY(question->height() >= question->minimumHeight());
    question->clear();
    auto *attach = window.findChild<QAction *>("menuSendSelectionToAi");
    QVERIFY(attach);
    attach->trigger();
    QVERIFY(assistant->findChild<QLabel *>("aiEditorAttachment")->isVisible());
    QVERIFY(question->toPlainText().isEmpty());
    original->editor->moveCursor(QTextCursor::End);

    window.findChild<QToolButton *>("newQuery")->click();
    auto *other = qobject_cast<QueryPane *>(tabs->currentWidget());
    QVERIFY(other && other != original);
    other->profileId = second.id;
    other->database = second.database;
    other->editor->setPlainText("SELECT 99;");
    question->setPlainText("写一条测试 SQL");
    QTest::keyClick(question, Qt::Key_Return, Qt::ControlModifier);
    QTRY_VERIFY(received.contains("SELECT id FROM customers;"));
    QVERIFY(received.contains("currentTab"));
    QVERIFY(received.contains("Generate SQL for the latest request"));
    QVERIFY(!received.contains("\"tools\":"));
    QVERIFY(!received.contains("SELECT 99;"));
    QVERIFY(!assistant->findChild<QPushButton *>("aiClearHistory")->isEnabled());
    QVERIFY(!assistant->findChild<QPushButton *>("aiNewChat")->isEnabled());

    const QString markdown = "## 查询草稿\n\n按 **客户** 统计，字段为 `customer_id`。👩‍💻\n\n"
                             "- 用于检查 SQL 草稿\n\n"
                             "| 字段 | 示例 |\n| --- | --- |\n| 编号 | 42 |\n\n"
                             "```sql\nSELECT 42;\n```\n\n"
                             "```json\n{\"total\": 42,\n\n"
                             " \"label\": \"A long sample label that wraps inside the narrow conversation pane\",\n"
                             " \"ready\": true}\n```\n";
    const auto replyJson = [&request](const QString &text) {
        const auto answer = QJsonDocument(QJsonObject{{"choices", QJsonArray{QJsonObject{
            {"message", QJsonObject{{"content", text}}}}}}}).toJson(QJsonDocument::Compact);
        request->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " +
                       QByteArray::number(answer.size()) + "\r\nConnection: close\r\n\r\n" + answer);
        request->disconnectFromHost();
    };
    const auto delta = [](const QString &text) {
        return QByteArray("data: ") + QJsonDocument(QJsonObject{{"choices", QJsonArray{QJsonObject{
            {"delta", QJsonObject{{"content", text}}}}}}}).toJson(QJsonDocument::Compact) + "\r\n\r\n";
    };
    QVERIFY(received.contains("\"stream\":true"));
    request->write("HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\n\r\n");
    const QString chunkEnd = "用于检查 SQL 草稿";
    const auto splitAt = markdown.indexOf(chunkEnd) + chunkEnd.size();
    request->write(delta(markdown.left(splitAt)));
    QTRY_VERIFY(assistant->findChild<QTextBrowser *>("aiPendingResponse") &&
        assistant->findChild<QTextBrowser *>("aiPendingResponse")->isVisible());
    auto *streamed = assistant->findChild<QTextBrowser *>("aiPendingResponse");
    QVERIFY(!streamed->toPlainText().contains(chunkEnd));
    QTRY_VERIFY(streamed->toPlainText().contains("查询草稿"));
    QTRY_VERIFY(streamed->toPlainText().contains(chunkEnd));
    QVERIFY(streamed->toPlainText().contains("👩‍💻"));
    QVERIFY(!streamed->toPlainText().contains(QChar::ReplacementCharacter));
    QVERIFY(request->state() == QAbstractSocket::ConnectedState);
    QVERIFY(!question->isReadOnly());
    QTest::keyClicks(question, "next draft");
    QTest::keyClick(question, Qt::Key_Enter, Qt::MetaModifier);
    QCOMPARE(question->toPlainText(), QString("next draft"));
    request->write(delta(markdown.mid(splitAt)) + "data: [DONE]\r\n\r\n");
    request->disconnectFromHost();
    QTRY_VERIFY(assistant->findChild<QTextBrowser *>("aiResponse") &&
                assistant->findChild<QTextBrowser *>("aiResponse")->isVisible());
    auto *displayed = assistant->findChild<QTextBrowser *>("aiResponse");
    QCOMPARE(question->toPlainText(), QString("next draft"));
    auto *open = assistant->findChild<QPushButton *>("aiOpenDraft");
    QVERIFY(open && open->isEnabled());
    QVERIFY(displayed->document()->begin().blockFormat().headingLevel() == 2);
    QVERIFY(displayed->document()->find("客户").charFormat().fontWeight() >= QFont::Bold);
    QVERIFY(displayed->document()->toHtml().contains("<table"));
    QVERIFY(!displayed->toPlainText().contains("```"));
    QCOMPARE(displayed->document()->find("SELECT").charFormat().foreground().color(), QColor("#315bb0"));
    QCOMPARE(displayed->document()->find("true").charFormat().foreground().color(), QColor("#315bb0"));
    auto *chat = displayed->document();
    const auto body = chat->defaultFont();
    const auto bodyPoints = body.pointSizeF() > 0 ? body.pointSizeF() : body.pixelSize() * 72.0 / displayed->logicalDpiY();
    QCOMPARE(chat->find("查询草稿").charFormat().fontPointSize(), bodyPoints + 1.5);
    QVERIFY(chat->find("customer_id").charFormat().fontPointSize() < bodyPoints);
    QVERIFY(chat->find("SELECT").charFormat().fontPointSize() < bodyPoints);

    const auto firstCode = chat->find("total").block();
    const auto lastCode = chat->find("ready").block();
    QVERIFY(firstCode.isValid() && firstCode.next().text().isEmpty() && lastCode.isValid());
    auto *documentLayout = chat->documentLayout();
    const auto firstRect = documentLayout->blockBoundingRect(firstCode);
    const auto lastRect = documentLayout->blockBoundingRect(lastCode);
    QImage background(chat->size().toSize(), QImage::Format_RGB32);
    background.fill(Qt::white);
    QPainter painter(&background);
    QAbstractTextDocumentLayout::PaintContext paintContext;
    documentLayout->draw(&painter, paintContext);
    painter.end();
    const int firstX = qCeil(firstRect.left() + firstCode.blockFormat().leftMargin());
    const int lastX = qFloor(firstRect.right());
    const auto codeBackground = QColor(quesail::activeThemeSpec().colors.bgSubtle).rgb();
    QVERIFY(firstX >= 0 && firstX < lastX && lastX <= background.width());
    for (int y = qCeil(firstRect.top()) + 1; y < qFloor(lastRect.bottom()) - 1; ++y) {
        const auto *pixels = reinterpret_cast<const QRgb *>(background.constScanLine(y));
        QVERIFY2(std::find(pixels + firstX, pixels + lastX, codeBackground) != pixels + lastX,
                 qPrintable(QString("Missing code background on row %1").arg(y)));
    }

    if (const auto path = qEnvironmentVariable("QUESAIL_AI_ASSISTANT_CAPTURE"); !path.isEmpty()) {
        auto *scroll = assistant->findChild<QScrollArea *>("aiTranscript");
        scroll->verticalScrollBar()->setValue(scroll->verticalScrollBar()->maximum());
        QVERIFY(assistant->grab().save(QDir(path).filePath("ai-chat-format-and-grip.png")));
    }
    QVERIFY(!displayed->openExternalLinks());
    QImage image(8, 8, QImage::Format_RGB32);
    image.fill(Qt::white);
    const auto imagePath = directory.filePath("fixture.png");
    QVERIFY(image.save(imagePath));
    QVERIFY(!displayed->document()->resource(QTextDocument::ImageResource, QUrl::fromLocalFile(imagePath)).isValid());
    const auto sendFollowingQuestion = [&](const QString &text) {
        received.clear();
        question->setPlainText(text);
        assistant->findChild<QPushButton *>("aiSend")->click();
    };
    const auto requestMessages = [&received] {
        const auto start = received.indexOf("\r\n\r\n");
        return start < 0 ? QJsonArray{} : QJsonDocument::fromJson(received.mid(start + 4)).object().value("messages").toArray();
    };
    sendFollowingQuestion("上一条 SQL 返回什么？");
    QTRY_COMPARE(requestMessages().size(), 4);
    QCOMPARE(requestMessages().at(1).toObject().value("content").toString(), QString("写一条测试 SQL"));
    QCOMPARE(requestMessages().at(2).toObject().value("content").toString(), markdown);
    replyJson("它会返回一个值。");
    QTRY_COMPARE(assistant->findChildren<QTextBrowser *>("aiResponse").size(), 2);
    QCOMPARE(assistant->findChildren<QTextBrowser *>("aiAsked").size(), 2);

    sendFollowingQuestion("把前两轮总结成一句话。");
    QTRY_COMPARE(requestMessages().size(), 6);
    QCOMPARE(requestMessages().at(4).toObject().value("content").toString(), QString("它会返回一个值。"));
    replyJson("前两轮确认了这条查询返回固定值。");
    QTRY_COMPARE(assistant->findChildren<QTextBrowser *>("aiResponse").size(), 3);
    QTRY_VERIFY(open->isEnabled());
    const auto *transcript = assistant->findChild<QScrollArea *>("aiTranscript");
    QVERIFY(transcript);
    QTRY_COMPARE(transcript->verticalScrollBar()->value(), transcript->verticalScrollBar()->maximum());
    if (const auto path = qEnvironmentVariable("QUESAIL_AI_ASSISTANT_CAPTURE"); !path.isEmpty()) {
        QCoreApplication::processEvents();
        QVERIFY(assistant->grab().save(QDir(path).filePath("ai-conversation.png")));
    }
    QSignalSpy execution(&window, &MainWindow::queryFinished);
    open->click();
    auto *draft = qobject_cast<QueryPane *>(tabs->currentWidget());
    QVERIFY(draft && draft != original && draft != other);
    QCOMPARE(draft->profileId, first.id);
    QCOMPARE(draft->editor->toPlainText(), QString("SELECT 42;"));
    QCOMPARE(original->editor->toPlainText(), QString("SELECT id FROM customers;"));
    QCOMPARE(other->editor->toPlainText(), QString("SELECT 99;"));
    QCOMPARE(execution.size(), 0);

    tabs->setCurrentWidget(other);
    other->editor->setPlainText("SELECT 99;\nSELECT missing FROM specimen;");
    quesail::QueryOutcome failed;
    failed.sessionId = other->sessionId;
    failed.failedStatement = 1;
    failed.result.error = "fixture column missing";
    failed.statementTrace.push_back({0, 0, 10, "SELECT 99;"});
    failed.statementTrace.push_back({1, 11, 40, "SELECT missing FROM specimen;"});
    const auto sql = other->editor->toPlainText();
    other->applyOutcome(failed, "fixture execution error", &second,
        {other->editor->document(), other->editor->document()->revision(), 0, int(sql.size())});
    QVERIFY(other->messages->hasAiError());
    question->clear();
    other->messages->fixWithAi();
    QCOMPARE(execution.size(), 0);
    QVERIFY(question->toPlainText().contains("修正"));
    received.clear();
    assistant->findChild<QPushButton *>("aiSend")->click();
    QTRY_VERIFY(received.contains("SELECT missing FROM specimen;"));
    QVERIFY(received.contains("fixture column missing"));
    QVERIFY(!received.contains("SELECT 99;"));
    QCOMPARE(requestMessages().size(), 8);
    const auto earlier = QJsonDocument::fromJson(requestMessages().at(1).toObject().value("content").toString().toUtf8()).object();
    QCOMPARE(earlier.value("question").toString(), QString("写一条测试 SQL"));
    QVERIFY(earlier.value("historicalDatabaseContext").toString().contains(first.name));
    QCOMPARE(requestMessages().at(2).toObject().value("content").toString(), markdown);
    question->setPlainText("保留正在写的草稿");
    assistant->findChild<QPushButton *>("aiStop")->click();
    QCOMPARE(question->toPlainText(), QString("保留正在写的草稿"));
    auto *history = assistant->findChild<QPushButton *>("aiHistory");
    QVERIFY(history && history->isEnabled());
    QVERIFY(assistant->findChildren<QTextBrowser *>("aiResponse").last()->toPlainText().contains("已停止"));
    history->click();
    auto *historySearch = assistant->findChild<QLineEdit *>("aiHistorySearch");
    auto *historyList = assistant->findChild<QListWidget *>("aiHistoryList");
    QVERIFY(historySearch && historyList);
    QCOMPARE(historyList->count(), 1);
    historySearch->setText("没有匹配的内容");
    QCOMPARE(historyList->item(0)->text(), QString("没有匹配的对话"));
    historySearch->setText("测试 SQL");
    QCOMPARE(historyList->count(), 1);
    QCOMPARE(historyList->item(0)->text().section('\n', 0, 0), QString("写一条测试 SQL"));
    assistant->findChild<QPushButton *>("aiHistoryPin")->click();
    QVERIFY(historyList->item(0)->text().startsWith("置顶"));
    if (const auto path = qEnvironmentVariable("QUESAIL_AI_ASSISTANT_CAPTURE"); !path.isEmpty()) {
        QCoreApplication::processEvents();
        QVERIFY(assistant->findChild<QFrame *>("aiHistoryPopup")->grab().save(QDir(path).filePath("ai-history.png")));
    }
    QTimer::singleShot(0, assistant, [assistant] {
        auto *editor = assistant->findChild<QDialog *>("aiChatTextDialog");
        QVERIFY(editor);
        editor->findChild<QLineEdit *>("aiChatTextValue")->setText("SQL 草稿验证");
        editor->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save)->click();
    });
    assistant->findChild<QPushButton *>("aiHistoryRename")->click();
    QCOMPARE(assistant->findChild<QLabel *>("aiConversationTitle")->text(), QString("SQL 草稿验证"));
    history->click();
    historySearch->setText("草稿验证");
    QTest::keyClick(historySearch, Qt::Key_Return);
    QCOMPARE(assistant->findChildren<QTextBrowser *>("aiResponse").size(), 4);
    open = assistant->findChild<QPushButton *>("aiOpenDraft");
    QVERIFY(open && open->isEnabled());
    auto prefs = quesail::loadAiAssistantPreferences(quesail::localStorePath(directory.path()));
    prefs.draftTarget = quesail::AiDraftTarget::MatchingEditor;
    quesail::saveAiAssistantPreferences(quesail::localStorePath(directory.path()), prefs);
    assistant->reloadModelSettings();
    const auto count = tabs->count();
    open->click();
    QCOMPARE(tabs->count(), count);
    QCOMPARE(tabs->currentWidget(), original);
    QCOMPARE(original->editor->toPlainText(), QString("SELECT id FROM customers;\n\nSELECT 42;"));
    QCOMPARE(other->editor->toPlainText(), sql);
    original->editor->undo();
    QCOMPARE(original->editor->toPlainText(), QString("SELECT id FROM customers;"));
    QCOMPARE(execution.size(), 0);

    assistant->findChild<QPushButton *>("aiNewChat")->click();
    sendFollowingQuestion("记住这个问题的内部代号");
    QTRY_COMPARE(requestMessages().size(), 2);
    const auto longReply = QString("编号 replay-fixture-head。\n\n") +
        QString("这是为了填满历史预算的测试段落。\n\n").repeated(2100) + "replay-fixture-tail";
    replyJson(longReply);
    QTRY_COMPARE(assistant->findChildren<QTextBrowser *>("aiResponse").size(), 1);
    sendFollowingQuestion("刚才给出的代号是什么");
    QTRY_COMPARE(requestMessages().size(), 4);
    const auto replayed = requestMessages().at(2).toObject().value("content").toString();
    QVERIFY(replayed.contains("replay-fixture-head") && replayed.contains("replay-fixture-tail"));
    QVERIFY(replayed.size() < longReply.size());
    assistant->findChild<QPushButton *>("aiStop")->click();
    sendFollowingQuestion("继续回答刚才的问题");
    QTRY_COMPARE(requestMessages().size(), 6);
    QCOMPARE(requestMessages().at(3).toObject().value("content").toString(), QString("刚才给出的代号是什么"));
    QVERIFY(requestMessages().at(4).toObject().value("content").toString().contains("did not finish"));
    assistant->findChild<QPushButton *>("aiStop")->click();

    assistant->findChild<QPushButton *>("aiNewChat")->click();
    tabs->setCurrentWidget(original);
    received.clear();
    question->setPlainText("返回两段独立的查询");
    QTest::keyClick(question, Qt::Key_Enter, Qt::MetaModifier);
    QTRY_COMPARE(requestMessages().size(), 2);
    replyJson("两条查询\n\n```sql\nSELECT 51;\n```\n\n```sql\nSELECT 52;\n```\n");
    QTRY_COMPARE(assistant->findChildren<QTextBrowser *>("aiResponse").size(), 1);
    auto *answer = assistant->findChild<QTextBrowser *>("aiResponse");
    QVector<QUrl> copyLinks, executeLinks;
    for (auto block = answer->document()->begin(); block.isValid(); block = block.next())
        for (auto part = block.begin(); !part.atEnd(); ++part) {
            const auto href = part.fragment().charFormat().anchorHref();
            if (href.endsWith("/copy")) copyLinks.append(QUrl(href));
            if (href.endsWith("/run")) executeLinks.append(QUrl(href));
        }
    QCOMPARE(copyLinks.size(), 2);
    QCOMPARE(executeLinks.size(), 2);
    Q_EMIT answer->anchorClicked(copyLinks.at(1));
    QCOMPARE(QApplication::clipboard()->text(), QString("SELECT 52;"));
    const auto beforeRun = tabs->count();
    Q_EMIT answer->anchorClicked(executeLinks.at(0));
    QTRY_COMPARE(execution.size(), 1);
    QCOMPARE(tabs->currentWidget(), original);
    QCOMPARE(tabs->count(), beforeRun);
    QVERIFY(original->editor->toPlainText().endsWith("SELECT 51;"));
    for (int i = 0; i < tabs->count(); ++i) if (auto *p = qobject_cast<QueryPane *>(tabs->widget(i)); p && p->profileId == first.id) p->setSafetyReviewPending(true);
    Q_EMIT answer->anchorClicked(executeLinks.at(1));
    for (int i = 0; i < tabs->count(); ++i) if (auto *p = qobject_cast<QueryPane *>(tabs->widget(i)); p && p->profileId == first.id) p->setSafetyReviewPending(false);
    QTRY_COMPARE(execution.size(), 2);
    QCOMPARE(tabs->count(), beforeRun + 1);
    auto *fresh = qobject_cast<QueryPane *>(tabs->currentWidget());
    QVERIFY(fresh && fresh != original);
    QCOMPARE(fresh->profileId, first.id);
    QCOMPARE(fresh->editor->toPlainText(), QString("SELECT 52;"));
}

void UiTest::aiScopeMemoryOrganizesThenRequiresSavingAndMatchesExactScope() {
    using namespace quesail;
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto workspace = localStorePath(directory.path());
    ConnectionProfile profile;
    profile.id = "memory-profile";
    profile.name = "Memory fixture";
    profile.driver = DatabaseKind::PostgreSQL;
    profile.database = "analytics";
    ProfileStore(workspace).save({profile});
    const QString original = "金额单位按万元呈现";
    const QString proposed = "月活使用有效账单口径";
    int automaticRequests = 0;
    QJsonObject automaticBody;
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost));
    connect(&server, &QTcpServer::newConnection, &server, [&] {
        auto *socket = server.nextPendingConnection();
        const auto bytes = std::make_shared<QByteArray>();
        connect(socket, &QTcpSocket::readyRead, socket, [&, socket, bytes] {
            *bytes += socket->readAll();
            const auto start = bytes->indexOf("\r\n\r\n");
            if (start < 0)
                return;
            static const QRegularExpression lengthHeader("Content-Length: (\\d+)",
                                                       QRegularExpression::CaseInsensitiveOption);
            const auto length = lengthHeader.match(QString::fromLatin1(bytes->left(start))).captured(1).toInt();
            if (length <= 0 || bytes->size() < start + 4 + length)
                return;
            const auto request = QJsonDocument::fromJson(bytes->mid(start + 4, length)).object();
            const auto message = request.value("messages").toArray().last().toObject().value("content").toString();
            const auto input = QJsonDocument::fromJson(message.toUtf8()).object();
            if (input.contains("recentConversation")) {
                ++automaticRequests;
                automaticBody = input;
            }
            const auto answer = input.contains("recentConversation") ? proposed :
                QStringLiteral("收到。") + input.value("scopeMemory").toString();
            const auto response = QJsonDocument(QJsonObject{{"choices", QJsonArray{
                QJsonObject{{"message", QJsonObject{{"content", answer}}}}}}}).toJson(QJsonDocument::Compact);
            socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\nContent-Length: " +
                          QByteArray::number(response.size()) + "\r\n\r\n" + response);
            socket->disconnectFromHost();
        });
    });
    AiProfile model;
    model.id = "memory-model";
    model.name = "Memory fixture";
    model.model = "fixture";
    model.sendApiKey = false;
    model.endpoint = QString("http://127.0.0.1:%1/v1/chat/completions").arg(server.serverPort());
    saveAiProfiles(workspace, {{model}, model.id});

    AiQueryContext context;
    context.profileId = profile.id;
    context.profileName = profile.name;
    context.executionIdentity = "memory-fixture-connection";
    context.database = profile.database;
    context.driver = profile.driver;
    context.schema = "billing";
    QHash<QString, AiProfileSecrets> sessionSecrets;
    AiAssistant assistant(directory.path(), [&](bool) { return context; }, [&] { return QVector<ConnectionProfile>{profile}; },
        [](const auto &, const auto &, auto) { return false; }, [](const auto &) { return false; },
        [](const auto &) { return std::optional<ConnectionProfile>{}; }, sessionSecrets, [] {}, [] {}, nullptr);
    assistant.resize(580, 720);
    assistant.show();
    auto *mode = assistant.findChild<QComboBox *>("aiMode");
    mode->setCurrentIndex(mode->findData("ask"));
    auto *memoryAction = assistant.findChild<QAction *>("aiEditScopeMemory");
    QVERIFY(memoryAction);
    const auto edit = [&](const std::function<void(QDialog &)> &update) {
        QTimer::singleShot(0, &assistant, [&] {
            auto *dialog = assistant.findChild<QDialog *>("aiScopeMemoryDialog");
            QVERIFY(dialog);
            const auto close = qScopeGuard([dialog] { if (dialog->isVisible()) dialog->reject(); });
            update(*dialog);
        });
        memoryAction->trigger();
    };
    const auto preview = [&] {
        QString text;
        QTimer::singleShot(0, &assistant, [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(dialog);
            const auto close = qScopeGuard([dialog] { dialog->reject(); });
            text = dialog->findChild<QPlainTextEdit *>()->toPlainText();
        });
        assistant.findChild<QPushButton *>("aiPreview")->click();
        return text;
    };
    edit([&](QDialog &dialog) {
        dialog.findChild<QPlainTextEdit *>("aiScopeMemoryText")->setPlainText(original);
        dialog.findChild<QCheckBox *>("aiScopeMemoryAutomatic")->setChecked(true);
        dialog.findChild<QPushButton *>("aiSaveScopeMemory")->click();
    });
    QVERIFY(preview().contains(original));
    auto *question = assistant.findChild<QPlainTextEdit *>("aiQuestion");
    auto *send = assistant.findChild<QPushButton *>("aiSend");
    for (int index = 0; index < 3; ++index) {
        question->setPlainText(QString("术语示例 %1").arg(index));
        send->click();
        QTRY_VERIFY(send->isVisible());
    }
    QTRY_COMPARE(automaticRequests, 1);
    QTRY_VERIFY(assistant.findChild<QLabel *>("aiStatus")->text().contains("已整理记忆建议"));
    QCOMPARE(automaticBody.value("recentConversation").toArray().size(), 3);
    QVERIFY(preview().contains(original));
    QVERIFY(!preview().contains(proposed));
    context.schema = "BILLING";
    QVERIFY(!preview().contains(original));
    context.schema = "billing";
    edit([&](QDialog &dialog) {
        auto *proposal = dialog.findChild<QPushButton *>("aiApplyScopeMemorySuggestion");
        QVERIFY(proposal->isVisible());
        proposal->click();
        QCOMPARE(dialog.findChild<QPlainTextEdit *>("aiScopeMemoryText")->toPlainText(), proposed);
        dialog.findChild<QPushButton *>("aiSaveScopeMemory")->click();
    });
    assistant.findChild<QPushButton *>("aiNewChat")->click();
    QVERIFY(preview().contains(proposed));
    context.schema = "BILLING";
    QVERIFY(!preview().contains(proposed));
    context.schema = "billing";
    context.database = "another";
    QVERIFY(!preview().contains(proposed));
    context.database = profile.database;
    context.executionIdentity = "different-connection";
    QVERIFY(!preview().contains(proposed));
    context.executionIdentity = "memory-fixture-connection";
    edit([&](QDialog &dialog) {
        dialog.findChild<QPlainTextEdit *>("aiScopeMemoryText")->clear();
        dialog.findChild<QPushButton *>("aiSaveScopeMemory")->click();
    });
    QVERIFY(!preview().contains(proposed));
}

void UiTest::aiContextFollowsTabsAndPinsManualDatabase() {
    using namespace quesail;
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto workspace = localStorePath(dir.path());
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost));
    QPointer<QTcpSocket> socket;
    QByteArray request;
    connect(&server, &QTcpServer::newConnection, this, [&] {
        socket = server.nextPendingConnection();
        connect(socket, &QTcpSocket::readyRead, &server, [&] { request += socket->readAll(); });
    });
    AiProfile model;
    model.id = "scope-model";
    model.name = "Context fixture";
    model.endpoint = QString("http://127.0.0.1:%1/v1/chat/completions").arg(server.serverPort());
    model.model = "fixture";
    model.sendApiKey = false;
    saveAiProfiles(workspace, {{model}, model.id});
    auto preferences = loadAiAssistantPreferences(workspace);
    preferences.sendCurrentSql = true;
    saveAiAssistantPreferences(workspace, preferences);

    ConnectionProfile connection;
    connection.id = "scope-connection";
    connection.name = "测试 PostgreSQL";
    connection.driver = DatabaseKind::PostgreSQL;
    connection.database = "default_catalog";
    auto activeDatabase = QString("default_catalog");
    auto makeContext = [&](const QString &id, const QString &database, const QString &schema) {
        AiQueryContext context;
        if (id == connection.id) {
            context.profileId = id;
            context.profileName = connection.name;
            context.identity = "test-scope";
            context.driver = connection.driver;
            context.database = database;
            context.schema = schema;
        }
        return context;
    };
    auto active = [&](bool includeSql) {
        auto context = makeContext(connection.id, activeDatabase, "active_schema");
        context.tabKind = "表数据";
        context.objectName = "fixture_current_table";
        context.objectKind = "table";
        context.hasCurrentSql = true;
        if (includeSql)
            context.currentSql = "SELECT 'current-editor-fixture'";
        return context;
    };
    QHash<QString, AiProfileSecrets> sessionSecrets;
    AiAssistant assistant(dir.path(), active, [&] { return QVector<ConnectionProfile>{connection}; },
        [](const auto &, const auto &, auto) { return false; }, [](const auto &) { return false; },
        [](const auto &) { return std::optional<ConnectionProfile>{}; }, sessionSecrets, [] {}, [] {}, nullptr);
    assistant.resize(480, 700);
    assistant.setSystemObjectVisibility([] { return false; });
    assistant.setContextSources(makeContext, [](const auto &) {
        return QVector<CatalogNode>{{"database", "manual_catalog", "manual_catalog"},
            {"database", "template1", "template1"},
            {"schema", "manual_schema", "manual_catalog", "manual_schema"},
            {"schema", "pg_catalog", "manual_catalog", "pg_catalog"}};
    });
    assistant.show();
    auto *contextPicker = assistant.findChild<QComboBox *>("aiContextPicker");
    auto *databasePicker = assistant.findChild<QComboBox *>("aiContextDatabase");
    auto *schemaPicker = assistant.findChild<QComboBox *>("aiContextSchema");
    auto *templatePicker = assistant.findChild<QPushButton *>("aiTemplatePicker");
    auto *skillPicker = assistant.findChild<QPushButton *>("aiSkillPicker");
    auto *question = assistant.findChild<QPlainTextEdit *>("aiQuestion");
    auto *send = assistant.findChild<QPushButton *>("aiSend");
    QVERIFY(contextPicker && databasePicker && schemaPicker && templatePicker && skillPicker && question && send);
    QVERIFY(!assistant.findChild<QLabel *>("aiQueryContext"));
    QCOMPARE(question->frameShape(), QFrame::NoFrame);
    QVERIFY(schemaPicker->isVisible() && templatePicker->isVisible() && skillPicker->isVisible());
    const auto schemaImage = quesail::ui::objectIcon("schema").pixmap(16, 16).toImage();
    QCOMPARE(schemaPicker->itemIcon(schemaPicker->currentIndex()).pixmap(16, 16).toImage(), schemaImage);
    QCOMPARE(contextPicker->geometry().center().y(), schemaPicker->geometry().center().y());
    QCOMPARE(templatePicker->geometry().center().y(), skillPicker->geometry().center().y());
    QVERIFY2(qAbs(schemaPicker->geometry().center().y() - skillPicker->geometry().center().y()) <= 1, qPrintable(QStringLiteral("schema=%1 skill=%2").arg(schemaPicker->geometry().center().y()).arg(skillPicker->geometry().center().y())));
    QCOMPARE(contextPicker->currentText(), QString("跟随标签页"));
    QVERIFY(contextPicker->accessibleDescription().contains("fixture_current_table"));
    question->setPlainText("Inspect the active tab.");
    send->click();
    QTRY_VERIFY(request.contains("current-editor-fixture"));
    QVERIFY(request.contains("fixture_current_table"));
    QVERIFY(request.contains("default_catalog"));
    const QByteArray body = R"({"choices":[{"message":{"content":"Fixture reply."}}]})";
    socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " +
                  QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
    socket->disconnectFromHost();
    QTRY_VERIFY(contextPicker->isEnabled());

    const auto selectOption = [](QComboBox *picker, const QString &query, const QString &id,
                                            const QString &capture = {}) {
        picker->showPopup();
        auto *popup = picker->findChild<QFrame *>("contextPickerPopup");
        QVERIFY(popup && popup->isVisible());
        auto *search = popup->findChild<QLineEdit *>("contextPickerSearch");
        QVERIFY(search);
        search->setText(query);
        if (const auto path = qEnvironmentVariable("QUESAIL_AI_CONTEXT_CAPTURE"); !capture.isEmpty() && !path.isEmpty())
            QVERIFY(popup->grab().save(QDir(path).filePath(capture)));
        QTest::keyClick(search, Qt::Key_Return);
        QVERIFY(!popup->isVisible());
        QCOMPARE(picker->currentData().toString(), id);
    };
    selectOption(contextPicker, "PostgreSQL", connection.id, "ai-connection-menu.png");
    QCOMPARE(contextPicker->currentText(), connection.name);
    selectOption(databasePicker, "manual_cat", "manual_catalog", "ai-database-menu.png");
    QCOMPARE(databasePicker->findData("template1"), -1);
    selectOption(schemaPicker, "manual_schema", "manual_schema");
    schemaPicker->showPopup();
    QCOMPARE(schemaPicker->itemIcon(0).pixmap(16, 16).toImage(), schemaImage);
    QCOMPARE(schemaPicker->itemIcon(schemaPicker->findData("manual_schema")).pixmap(16, 16).toImage(), schemaImage);
    schemaPicker->hidePopup();
    QCOMPARE(schemaPicker->findData("pg_catalog"), -1);
    activeDatabase = "another_active_catalog";
    assistant.refreshContext();
    QCOMPARE(databasePicker->currentText(), QString("manual_catalog"));
    QCOMPARE(schemaPicker->currentText(), QString("manual_schema"));
    request.clear();
    question->setPlainText("Use the chosen database.");
    send->click();
    QTRY_VERIFY(request.contains("manual_schema"));
    QVERIFY(request.contains("manual_catalog"));
    QVERIFY(!request.contains("another_active_catalog"));
    QVERIFY(!request.contains("current-editor-fixture"));
    QVERIFY(!request.contains("fixture_current_table"));
    socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " +
                  QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
    socket->disconnectFromHost();
    QTRY_VERIFY(contextPicker->isEnabled());
    if (const auto path = qEnvironmentVariable("QUESAIL_AI_CONTEXT_CAPTURE"); !path.isEmpty())
        QVERIFY(assistant.grab().save(QDir(path).filePath("ai-compact-workspace.png")));
    QHash<QString, AiProfileSecrets> restoredSecrets;
    AiAssistant restored(dir.path(), active, [&] { return QVector<ConnectionProfile>{connection}; },
        [](const auto &, const auto &, auto) { return false; }, [](const auto &) { return false; },
        [](const auto &) { return std::optional<ConnectionProfile>{}; }, restoredSecrets, [] {}, [] {}, nullptr);
    restored.setContextSources(makeContext, [](const auto &) { return QVector<CatalogNode>{}; });
    QCOMPARE(restored.findChild<QComboBox *>("aiContextDatabase")->currentText(), QString("manual_catalog"));
    QCOMPARE(restored.findChild<QComboBox *>("aiContextSchema")->currentText(), QString("manual_schema"));

    selectOption(contextPicker, "跟随", QString{});
    QCOMPARE(contextPicker->currentText(), QString("跟随标签页"));
    QCOMPARE(databasePicker->currentText(), QString("another_active_catalog"));
    const auto checkScope = [&](DatabaseKind driver, bool database, bool schema) {
        connection.driver = driver;
        assistant.refreshContext();
        QCOMPARE(databasePicker->isVisible(), database);
        QCOMPARE(schemaPicker->isVisible(), schema);
        QVERIFY(templatePicker->isVisible() && skillPicker->isVisible());
    };
    checkScope(DatabaseKind::MySQL, true, false);
    checkScope(DatabaseKind::OceanBase, true, false);
    checkScope(DatabaseKind::HighGo, true, true);
    checkScope(DatabaseKind::Oracle, false, true);
    checkScope(DatabaseKind::SQLite, false, false);
    checkScope(DatabaseKind::DuckDb, false, true);
    checkScope(DatabaseKind::MongoDb, true, false);
    checkScope(DatabaseKind::Kafka, false, false);
    checkScope(DatabaseKind::Etcd, false, false);
}

void UiTest::aiComposerUsesCodexCliForWriteReview() {
#ifdef Q_OS_WIN
    QSKIP("The Codex CLI fixture uses a POSIX script.");
#endif
    using namespace quesail;
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QFile fixture(dir.filePath("codex-review-fixture"));
    QVERIFY(fixture.open(QIODevice::WriteOnly));
    QVERIFY(fixture.write(R"SH(#!/bin/sh
cat >/dev/null
case "$*" in
  *"-a never"*"--sandbox read-only"*--read-only*--allow-review-request*'mcp_servers.quesail.tools.quesail_propose_sql.approval_mode="approve"'*) ;;
  *) exit 1 ;;
esac
printf '%s\n' '{"type":"item.completed","item":{"type":"agent_message","text":"CLI review fixture"}}'
)SH") > 0);
    QVERIFY(fixture.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
    fixture.close();

    const auto workspace = localStorePath(dir.path());
    ConnectionProfile connection;
    connection.id = "cli-review-connection";
    connection.driver = DatabaseKind::SQLite;
    connection.database = dir.filePath("fixture.sqlite");
    ProfileStore(workspace).save({connection});
    QJsonObject policy;
    setAgentPermission(policy, connection, AgentPermission::ReadOnly);
    setAgentWriteReview(policy, connection, true);
    saveAgentPolicy(workspace, policy);
    AiProfile model;
    model.id = "cli-review-model";
    model.name = "Codex review fixture";
    model.provider = AiProviderKind::Codex;
    model.executable = fixture.fileName();
    saveAiProfiles(workspace, {{model}, model.id});

    AiQueryContext context;
    context.profileId = connection.id;
    context.driver = connection.driver;
    context.database = connection.database;
    context.schema = "main";
    QHash<QString, AiProfileSecrets> sessionSecrets;
    AiAssistant assistant(dir.path(), [&](bool) { return context; }, [&] { return QVector<ConnectionProfile>{connection}; },
        [](const auto &, const auto &, auto) { return false; }, [](const auto &) { return false; },
        [](const auto &) { return std::optional<ConnectionProfile>{}; }, sessionSecrets, [] {}, [] {}, nullptr);
    assistant.show();
    auto *mode = assistant.findChild<QComboBox *>("aiMode");
    auto *question = assistant.findChild<QPlainTextEdit *>("aiQuestion");
    auto *sendButton = assistant.findChild<QPushButton *>("aiSend");
    QVERIFY(mode && question && sendButton);
    const auto review = mode->findData("agent/review");
    QVERIFY(review >= 0);
    mode->setCurrentIndex(review);
    question->setPlainText("Submit an update for review.");
    sendButton->click();
    QTRY_VERIFY(assistant.findChild<QTextBrowser *>("aiResponse"));
    QCOMPARE(assistant.findChild<QTextBrowser *>("aiResponse")->toPlainText().trimmed(), QString("CLI review fixture"));
}

void UiTest::apiAgentExecutesOnlyTheStructuredSqlCall() {
    using namespace quesail;
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto workspace = localStorePath(directory.path());
    ConnectionProfile profile;
    profile.id = "api-harness-sqlite";
    profile.name = "Harness fixture";
    profile.driver = DatabaseKind::SQLite;
    profile.database = quesail::test::sqliteFixture(directory.path());
    ProfileStore(workspace).save({profile});
    QJsonObject policy;
    setAgentPermission(policy, profile, AgentPermission::FullAccess);
    saveAgentPolicy(workspace, policy);

    const QString script = "CREATE TABLE main.harness_receipts (id INTEGER);\n"
                           "INSERT INTO main.harness_receipts VALUES (7);";
    const QString failingScript = "INSERT INTO main.harness_receipts VALUES (11);\n"
                                  "INSERT INTO main.harness_missing VALUES (12);";
    const QString malformedIndex = "CREATE INDEX harness_index (id);";
    const QString correctedIndex = "CREATE INDEX harness_index ON harness_receipts (id);";
    const QString firstProgress = "我会先准备测试表。";
    const QString secondProgress = "我会按当前模式修正对象名。";
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost));
    QVector<QJsonObject> requests;
    std::function<void()> resumeSecondReply;
    const auto sqlCall = [](int step, const QString &sql) {
        const auto arguments = QJsonDocument(QJsonObject{{"sql", sql}}).toJson(QJsonDocument::Compact);
        const QJsonObject function{{"name", "quesail_execute_sql"}, {"arguments", QString::fromUtf8(arguments)}};
        const QJsonObject call{{"id", QString("write-%1").arg(step)}, {"type", "function"}, {"function", function}};
        return QJsonObject{{"tool_calls", QJsonArray{call}}};
    };
    connect(&server, &QTcpServer::newConnection, &server, [&] {
        auto *socket = server.nextPendingConnection();
        auto bytes = std::make_shared<QByteArray>();
        connect(socket, &QTcpSocket::readyRead, socket, [&, socket, bytes] {
            *bytes += socket->readAll();
            const auto start = bytes->indexOf("\r\n\r\n");
            if (start < 0)
                return;
            static const QRegularExpression contentLength("Content-Length: (\\d+)",
                QRegularExpression::CaseInsensitiveOption);
            const auto length = contentLength.match(QString::fromLatin1(bytes->left(start))).captured(1).toInt();
            if (length <= 0 || bytes->size() < start + 4 + length)
                return;
            requests.push_back(QJsonDocument::fromJson(bytes->mid(start + 4, length)).object());
            const auto step = requests.size();
            QJsonObject reply;
            if (step == 1) {
                reply = sqlCall(step, "INSERT INTO other.harness_receipts VALUES (8);");
                reply.insert("content", firstProgress);
            } else if (step == 2) {
                reply = sqlCall(step, script);
                reply.insert("content", secondProgress);
            } else if (step == 3)
                reply = sqlCall(step, "INSERT INTO main.harness_receipts VALUES (9);");
            else if (step == 5 || step == 6)
                reply = sqlCall(step, failingScript);
            else if (step == 7)
                reply = sqlCall(step, "INSERT INTO main.harness_receipts VALUES (11);");
            else if (step == 9)
                reply = sqlCall(step, "DELETE FROM main.harness_receipts;");
            else if (step == 11)
                reply = sqlCall(step, malformedIndex);
            else if (step == 13)
                reply = sqlCall(step, correctedIndex);
            else
                reply = {{"content", "已完成。\n\n```sql\nINSERT INTO main.harness_receipts VALUES (10);\n```"}};
            const QJsonObject usage{{"prompt_tokens", 51}, {"completion_tokens", 9}};
            QByteArray response;
            QByteArray contentType = "application/json";
            if (step == 1) {
                const auto frame = [](const QJsonObject &event) {
                    return "data: " + QJsonDocument(event).toJson(QJsonDocument::Compact) + "\n\n";
                };
                const QJsonObject textDelta{{"content", firstProgress}, {"reasoning_content", "private-fixture"}};
                auto call = reply.value("tool_calls").toArray().first().toObject();
                call.insert("index", 0);
                const QJsonObject toolDelta{{"tool_calls", QJsonArray{call}}};
                const QJsonObject textChoice{{"delta", textDelta}};
                const QJsonObject toolChoice{{"delta", toolDelta}, {"finish_reason", "tool_calls"}};
                response = frame({{"choices", QJsonArray{textChoice}}}) + frame({{"choices", QJsonArray{toolChoice}}}) +
                    frame({{"usage", usage}}) + "data: [DONE]\n\n";
                contentType = "text/event-stream";
            } else {
                const QJsonObject choice{{"message", reply}};
                response = QJsonDocument(QJsonObject{{"choices", QJsonArray{choice}}, {"usage", usage}})
                    .toJson(QJsonDocument::Compact);
            }
            const auto respond = [socket, contentType, response] {
                socket->write("HTTP/1.1 200 OK\r\nContent-Type: " + contentType + "\r\nConnection: close\r\nContent-Length: " +
                              QByteArray::number(response.size()) + "\r\n\r\n" + response);
                socket->disconnectFromHost();
            };
            if (step == 2)
                resumeSecondReply = respond;
            else
                respond();
        });
    });
    AiProfile model;
    model.id = "api-harness-fixture";
    model.name = "Harness fixture";
    model.model = "fixture";
    model.sendApiKey = false;
    model.endpoint = QString("http://127.0.0.1:%1/v1/chat/completions").arg(server.serverPort());
    saveAiProfiles(workspace, {{model}, model.id});

    MainWindow window(directory.path(), nullptr, nullptr, false);
    window.resize(1200, 800);
    window.show();
    auto *tabs = window.findChild<QTabWidget *>("queryTabs");
    auto *original = qobject_cast<QueryPane *>(tabs->currentWidget());
    QVERIFY(original);
    original->profileId = profile.id;
    original->database = profile.database;
    window.findChild<QAction *>("menuAiAssistant")->trigger();
    auto *assistant = window.findChild<AiAssistant *>("aiAssistant");
    auto *mode = assistant->findChild<QComboBox *>("aiMode");
    auto *send = assistant->findChild<QPushButton *>("aiSend");
    mode->setCurrentIndex(mode->findData("agent/direct"));
    assistant->findChild<QPlainTextEdit *>("aiQuestion")->setPlainText("创建测试表并插入一行");
    send->click();
    QTRY_VERIFY(bool(resumeSecondReply));
    auto *liveProgress = assistant->findChild<QTextBrowser *>("aiAgentProgress");
    QVERIFY(liveProgress && liveProgress->isVisible());
    QCOMPARE(liveProgress->toPlainText(), firstProgress);
    resumeSecondReply();
    QTRY_VERIFY(send->isVisible() && requests.size() == 4);
    QVERIFY(QJsonDocument(requests.first().value("tools").toArray()).toJson().contains("quesail_execute_sql"));
    const auto receipt = [&requests](int step) {
        const auto message = requests.at(step).value("messages").toArray().last().toObject();
        return QJsonDocument::fromJson(message.value("content").toString().toUtf8()).object();
    };
    QCOMPARE(receipt(1).value("error").toObject().value("code").toString(), QString("SQL_PREFLIGHT_REJECTED"));
    QCOMPARE(receipt(2).value("state").toString(), QString("executed"));
    QCOMPARE(receipt(2).value("attemptedStatements").toInt(), 2);
    QCOMPARE(receipt(2).value("executedStatements").toInt(), 2);
    QVERIFY(receipt(2).value("committed").toBool());
    QCOMPARE(receipt(2).value("affectedRows").toInt(), 1);
    QCOMPARE(receipt(3).value("error").toObject().value("code").toString(), QString("SQL_ALREADY_DISPATCHED"));
    auto *card = assistant->findChild<QFrame *>("aiSqlAction");
    QVERIFY(card);
    QCOMPARE(card->findChild<QPlainTextEdit *>("aiSqlText")->toPlainText(), script);
    QCOMPARE(card->property("sqlState").toString(), QString("executed"));
    const auto answer = assistant->findChild<QTextBrowser *>("aiResponse")->toPlainText();
    QVERIFY(answer.contains("已完成"));
    QVERIFY(!answer.contains(firstProgress));
    auto *progressToggle = assistant->findChild<QPushButton *>("aiAgentProgressToggle");
    auto *savedProgress = assistant->findChild<QTextBrowser *>("aiAgentProgress");
    QVERIFY(progressToggle && savedProgress && savedProgress->isHidden());
    progressToggle->click();
    QTRY_VERIFY(savedProgress->isVisible());
    const auto expectedProgress = firstProgress + "\n\n" + secondProgress;
    QCOMPARE(savedProgress->toPlainText(), expectedProgress);
    const auto history = QJsonDocument::fromJson(readWorkspaceSecret(workspace, "ai-history-v2")).array();
    QVERIFY(!history.isEmpty());
    QCOMPARE(history.last().toObject().value("agentProgress").toString(), expectedProgress);
    QHash<QString, AiProfileSecrets> restoredSecrets;
    AiAssistant restored(directory.path(), [](bool) { return AiQueryContext{}; },
                         [profile] { return QVector<ConnectionProfile>{profile}; }, {}, {}, {}, restoredSecrets,
                         {}, {}, nullptr);
    auto *restoredProgress = restored.findChild<QTextBrowser *>("aiAgentProgress");
    QVERIFY(restoredProgress);
    QCOMPARE(restoredProgress->toPlainText(), expectedProgress);
    QVERIFY(assistant->findChild<QPlainTextEdit *>("aiToolTrace")->toPlainText().contains("输入 204 · 输出 36"));
    auto *question = assistant->findChild<QPlainTextEdit *>("aiQuestion");
    tabs->setCurrentWidget(original);
    question->setPlainText("测试脚本中第二条 SQL 执行失败后的回滚");
    send->click();
    QTRY_VERIFY(send->isVisible() && requests.size() == 8);
    const auto failed = receipt(5);
    QCOMPARE(failed.value("state").toString(), QString("failed"));
    QCOMPARE(failed.value("failedStatement").toInt(), 2);
    QCOMPARE(failed.value("attemptedStatements").toInt(), 2);
    QVERIFY(failed.value("rolledBack").toBool());
    QVERIFY(!failed.value("executionUnknown").toBool());
    QVERIFY(failed.value("canRetry").toBool());
    QVERIFY(failed.value("detail").toString().contains("harness_missing"));
    QCOMPARE(receipt(6).value("error").toObject().value("code").toString(), QString("SQL_RETRY_REQUIRES_CORRECTION"));
    const auto corrected = receipt(7);
    QCOMPARE(corrected.value("state").toString(), QString("executed"));
    QVERIFY(corrected.value("committed").toBool());
    QVERIFY(!corrected.value("canRetry").toBool(true));

    QTimer confirmation;
    bool rejected = false;
    connect(&confirmation, &QTimer::timeout, &window, [&] {
        auto *dialog = window.findChild<quesail::ui::MessageDialog *>("confirmQuerySafety");
        if (dialog && dialog->isVisible()) {
            rejected = true;
            dialog->reject();
        }
    });
    tabs->setCurrentWidget(original);
    confirmation.start(10);
    question->setPlainText("清空测试表，验证查询安全确认");
    send->click();
    QTRY_VERIFY(send->isVisible() && requests.size() == 10);
    QVERIFY(rejected);
    QCOMPARE(receipt(9).value("state").toString(), QString("cancelled"));
    QVERIFY(!receipt(9).value("canRetry").toBool(true));
    const auto rows = connectDatabase(profile)->execute("SELECT id FROM harness_receipts ORDER BY id", {}, cancellation()).rows;
    QCOMPARE(rows.size(), 2);
    QCOMPARE(rows.first().first().toInt(), 7);
    QCOMPARE(rows.last().first().toInt(), 11);

    tabs->setCurrentWidget(original);
    question->setPlainText("创建测试索引");
    send->click();
    QTRY_VERIFY(send->isVisible() && requests.size() == 12);
    const auto rejectedIndex = receipt(11).value("error").toObject();
    QCOMPARE(rejectedIndex.value("code").toString(), QString("SQL_PREFLIGHT_REJECTED"));
    const auto detail = rejectedIndex.value("message").toString();
    QVERIFY2(detail.contains("expected 'ON'"), qPrintable(detail));
    QVERIFY(detail.contains("附近 SQL"));

    tabs->setCurrentWidget(original);
    question->setPlainText("修正上次的错误并继续执行");
    send->click();
    QTRY_VERIFY(send->isVisible() && requests.size() == 14);
    const auto followUp = QJsonDocument(requests.at(12).value("messages").toArray()).toJson(QJsonDocument::Compact);
    QVERIFY(followUp.contains("expected 'ON'"));
    QVERIFY(followUp.contains(malformedIndex.toUtf8()));
    QVERIFY(!followUp.contains("harness_missing"));
    QCOMPARE(receipt(13).value("state").toString(), QString("executed"));
}

void UiTest::aiExecutesSqlFromChatOnTheOriginalDatabase() {
#ifdef Q_OS_WIN
    QSKIP("The Codex CLI fixture uses a POSIX script.");
#endif
    using namespace quesail;
    QTemporaryDir directory, otherDirectory;
    QVERIFY(directory.isValid() && otherDirectory.isValid());
    const auto workspace = localStorePath(directory.path());
    ConnectionProfile first, second;
    first.id = "ai-chat-sql-first";
    first.name = "审批测试 · SQLite";
    first.driver = DatabaseKind::SQLite;
    first.database = quesail::test::sqliteFixture(directory.path());
    second = first;
    second.id = "ai-chat-sql-second";
    second.name = "另一个连接";
    second.database = quesail::test::sqliteFixture(otherDirectory.path());
    ProfileStore(workspace).save({first, second});
    QJsonObject policy;
    setAgentPermission(policy, first, AgentPermission::FullAccess);
    setAgentPermission(policy, second, AgentPermission::FullAccess);
    saveAgentPolicy(workspace, policy);

    const QString reviewSql = "CREATE TABLE chat_reviewed (id INTEGER);";
    const QString directSql = "CREATE TABLE main.chat_direct (id INTEGER);\nINSERT INTO main.chat_direct VALUES (7);";
    const QString sampleSql = "CREATE TABLE main.chat_example (id INTEGER);";
    const QString extraSampleSql = "CREATE TABLE main.chat_extra_example (id INTEGER);";
    QVERIFY(!canExecuteAgentDirectSql(workspace, directSql, first, second.database, {}));
    const auto review = submitScopedAgentReview(workspace, {first.id, first.database, {}}, {{"sql", reviewSql}});
    QVERIFY2(bool(review), qPrintable(review.message));
    const auto packet = [](const QJsonObject &item) {
        return QJsonDocument(QJsonObject{{"type", "item.completed"}, {"item", item}}).toJson(QJsonDocument::Compact) + '\n';
    };
    QFile fixture(directory.filePath("codex-chat-sql-fixture"));
    QVERIFY(fixture.open(QIODevice::WriteOnly));
    QByteArray script = "#!/bin/sh\ncat > \"$(dirname \"$0\")/last-prompt\"\ncase \"$*\" in\n";
    script += "*--allow-review-request*) cat <<'REVIEW'\n";
    script += packet({{"type", "mcp_tool_call"}, {"server", "quesail"}, {"tool", "quesail_propose_sql"},
        {"status", "completed"}, {"result", QJsonObject{{"content", QJsonArray{
            QJsonObject{{"type", "text"}, {"text", QString::fromUtf8(QJsonDocument(review.json()).toJson(QJsonDocument::Compact))}}
        }}}}});
    script += packet({{"type", "agent_message"}, {"text", "请查看这次写入申请。"}});
    script += "REVIEW\n;;\n*)\n"
              "dir=$(dirname \"$0\")\n"
              "i=0; until test -f \"$dir/release-direct\"; do\n"
              "  test \"$i\" -lt 150 || exit 1\n"
              "  i=$((i + 1)); sleep 0.05\n"
              "done\n"
              "if grep -q recover_fixture_only \"$dir/last-prompt\"; then cat <<'RECOVER'\n";
    script += packet({{"type", "agent_message"}, {"text", "```sql\nINSERT INTO main.chat_direct VALUES (10);\n```\n"}});
    script += "RECOVER\nelif grep -q fail_batch_fixture_only \"$dir/last-prompt\"; then cat <<'FAIL_BATCH'\n";
    script += packet({{"type", "agent_message"}, {"text", "```sql\nINSERT INTO main.chat_direct VALUES (8);\n"
        "INSERT INTO main.chat_missing VALUES (5);\nINSERT INTO main.chat_direct VALUES (9);\n```\n"}});
    script += "FAIL_BATCH\nelif grep -q fail_single_fixture_only \"$dir/last-prompt\"; then cat <<'FAIL_SINGLE'\n";
    script += packet({{"type", "agent_message"}, {"text", "```sql\nINSERT INTO main.chat_missing VALUES (5);\n```\n"}});
    script += "FAIL_SINGLE\nelif grep -q risk_fixture_only \"$dir/last-prompt\"; then cat <<'RISK'\n";
    script += packet({{"type", "agent_message"}, {"text", "```sql\nDELETE FROM main.chat_direct;\n```\n"}});
    script += "RISK\nelif grep -q explain_fixture_only \"$dir/last-prompt\"; then cat <<'SAMPLE'\n";
    script += packet({{"type", "agent_message"}, {"text", "这是草稿。\n\n```sql\n" + sampleSql + "\n```\n\n第二段。\n\n```sql\n" + extraSampleSql + "\n```\n"}});
    script += "SAMPLE\nelse cat <<'DIRECT'\n";
    script += packet({{"type", "agent_message"}, {"text", "我会先检查当前数据库。"}});
    script += packet({{"type", "agent_message"}, {"text", "```sql\n" + directSql + "\n```\n"}});
    script += "DIRECT\nfi\n;;\nesac\n";
    QVERIFY(fixture.write(script) == script.size());
    QVERIFY(fixture.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
    fixture.close();
    AiProfile model;
    model.id = "chat-sql-cli-fixture";
    model.name = "Codex CLI fixture";
    model.provider = AiProviderKind::Codex;
    model.executable = fixture.fileName();
    saveAiProfiles(workspace, {{model}, model.id});

    MainWindow window(directory.path(), nullptr, nullptr, false);
    window.resize(1200, 800);
    window.show();
    auto *tabs = window.findChild<QTabWidget *>("queryTabs");
    auto *original = qobject_cast<QueryPane *>(tabs->currentWidget());
    QVERIFY(original);
    original->profileId = first.id;
    original->database = first.database;
    window.findChild<QAction *>("menuAiAssistant")->trigger();
    auto *assistant = window.findChild<AiAssistant *>("aiAssistant");
    QVERIFY(assistant && assistant->isVisible());
    auto *mode = assistant->findChild<QComboBox *>("aiMode");
    auto *question = assistant->findChild<QPlainTextEdit *>("aiQuestion");
    auto *send = assistant->findChild<QPushButton *>("aiSend");
    const auto statusImage = [](const QFrame *card) {
        const auto *icon = card->findChild<QLabel *>("aiSqlStateIcon");
        return icon ? icon->property("pixmap").value<QPixmap>().toImage() : QImage{};
    };
    const auto tableExists = [](const ConnectionProfile &profile, const QString &table) {
        return connectDatabase(profile)->execute(
            "SELECT 1 FROM sqlite_master WHERE type = 'table' AND name = '" + table + "'", {}, cancellation()).rows.size() == 1;
    };

    QApplication::setActiveWindow(&window);
    question->setFocus();
    QTRY_VERIFY(question->hasFocus());
    QTest::keyClicks(question, "@customers");
    QListView *objects = nullptr;
    for (auto *widget : QApplication::allWidgets())
        if (widget->objectName() == "aiObjectSuggestions" && qobject_cast<QListView *>(widget))
            objects = qobject_cast<QListView *>(widget);
    QVERIFY(objects);
    QTRY_VERIFY(objects->isVisible() && objects->currentIndex().data().toString().endsWith("customers"));
    QTest::keyClick(question, Qt::Key_Return);
    QVERIFY(question->toPlainText().contains("customers "));
    assistant->findChild<QCheckBox *>("aiIncludeSchema")->setChecked(false);

    QVERIFY(mode->findData("agent/review") >= 0);
    mode->setCurrentIndex(mode->findData("agent/review"));
    question->setPlainText("提交建表审批");
    send->click();
    QTRY_VERIFY(send->isVisible() && assistant->findChild<QFrame *>("aiSqlAction"));
    auto *reviewCard = assistant->findChild<QFrame *>("aiSqlAction");
    QVERIFY(!reviewCard->property("direct").toBool());
    const auto *reviewScript = reviewCard->findChild<QPlainTextEdit *>("aiSqlText");
    QCOMPARE(reviewScript->frameShape(), QFrame::NoFrame);
    QCOMPARE(reviewScript->toPlainText(), reviewSql);
    QTRY_VERIFY(!reviewScript->document()->firstBlock().layout()->formats().isEmpty());
    QCOMPARE(reviewCard->findChild<QLabel *>("aiSqlState")->text(), QString("待审核"));
    const auto pendingIcon = statusImage(reviewCard);
    QVERIFY(!pendingIcon.isNull());
    auto *copyReview = reviewCard->findChild<QPushButton *>("aiSqlCopy");
    QVERIFY(copyReview);
    copyReview->click();
    QCOMPARE(QApplication::clipboard()->text(), reviewSql);
    QCOMPARE(copyReview->text(), QString("已复制"));
    QVERIFY(!tableExists(first, "chat_reviewed"));
    if (const auto path = qEnvironmentVariable("QUESAIL_AI_INLINE_CAPTURE"); !path.isEmpty())
        QVERIFY(assistant->grab().save(QDir(path).filePath("ai-inline-review.png")));
    reviewCard->findChild<QPushButton *>("aiSqlConfirm")->click();
    QTRY_COMPARE(reviewCard->findChild<QLabel *>("aiSqlState")->text(), QString("已执行"));
    const auto executedIcon = statusImage(reviewCard);
    QVERIFY(!executedIcon.isNull() && executedIcon != pendingIcon);
    QVERIFY(copyReview->isEnabled());
    QCOMPARE(agentReviews(workspace).first().toObject().value("state").toString(), QString("executed"));
    QVERIFY(tableExists(first, "chat_reviewed"));

    const auto gatePath = directory.filePath("release-direct");
    const auto releaseReply = [&gatePath] {
        QFile gate(gatePath);
        return gate.open(QIODevice::WriteOnly);
    };
    tabs->setCurrentWidget(original);
    QVERIFY(mode->findData("agent/direct") >= 0);
    mode->setCurrentIndex(mode->findData("agent/direct"));
    // Object tabs supply SQLite's explicit main schema; query editors use the implicit default.
    original->schema = "main";
    question->setPlainText("直接执行建表并插入一行");
    send->click();
    QTRY_VERIFY(!send->isVisible());
    window.findChild<QToolButton *>("newQuery")->click();
    auto *otherTab = qobject_cast<QueryPane *>(tabs->currentWidget());
    QVERIFY(otherTab && otherTab != original);
    otherTab->profileId = second.id;
    otherTab->database = second.database;
    QVERIFY(!tableExists(first, "chat_direct"));
    QVERIFY(releaseReply());
    QTRY_VERIFY(send->isVisible() && assistant->findChildren<QFrame *>("aiSqlAction").size() == 2);
    auto *directCard = assistant->findChildren<QFrame *>("aiSqlAction").last();
    QVERIFY(directCard->property("direct").toBool());
    QVERIFY(!directCard->findChild<QPushButton *>("aiSqlConfirm"));
    auto *directScript = directCard->findChild<QPlainTextEdit *>("aiSqlText");
    QCOMPARE(directScript->toPlainText(), directSql);
    QVERIFY(directScript->isReadOnly());
    QTRY_COMPARE(directCard->findChild<QLabel *>("aiSqlState")->text(), QString("已执行"));
    if (const auto path = qEnvironmentVariable("QUESAIL_AI_INLINE_CAPTURE"); !path.isEmpty())
        QVERIFY(directCard->grab().save(QDir(path).filePath("ai-direct-card.png")));
    auto *resizeHandle = directCard->findChild<QWidget *>("aiSqlResizeHandle");
    QVERIFY(resizeHandle);
    QTRY_VERIFY(resizeHandle->isVisible());
    QCOMPARE(resizeHandle->cursor().shape(), Qt::SizeVerCursor);
    const auto height = directScript->height();
    const auto handlePoint = resizeHandle->rect().center();
    const QPoint delta(0, 38);
    const auto globalPoint = resizeHandle->mapToGlobal(handlePoint);
    QTest::mousePress(resizeHandle, Qt::LeftButton, Qt::NoModifier, handlePoint);
    QMouseEvent drag(QEvent::MouseMove, handlePoint + delta, globalPoint + delta,
                     Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(resizeHandle, &drag);
    QTest::mouseRelease(resizeHandle, Qt::LeftButton, Qt::NoModifier, handlePoint);
    QTRY_COMPARE(directScript->height(), height + delta.y());
    QTest::keyClick(resizeHandle, Qt::Key_Up);
    QCOMPARE(directScript->height(), height + delta.y() - directScript->fontMetrics().lineSpacing());
    QTRY_VERIFY(!directScript->document()->lastBlock().layout()->formats().isEmpty());
    QTRY_COMPARE(directCard->findChild<QLabel *>("aiSqlState")->text(), QString("已执行"));
    QCOMPARE(statusImage(directCard), executedIcon);
    auto selection = directScript->textCursor();
    selection.select(QTextCursor::WordUnderCursor);
    directScript->setTextCursor(selection);
    QVERIFY(selection.hasSelection());
    directCard->findChild<QPushButton *>("aiSqlCopy")->click();
    QCOMPARE(QApplication::clipboard()->text(), directSql);
    if (const auto path = qEnvironmentVariable("QUESAIL_AI_INLINE_CAPTURE"); !path.isEmpty())
        QVERIFY(assistant->grab().save(QDir(path).filePath("ai-inline-direct.png")));
    QCOMPARE(agentReviews(workspace).size(), 1);
    const auto verified = connectDatabase(first)->execute("SELECT id FROM chat_direct", {}, cancellation());
    QCOMPARE(verified.rows.size(), 1);
    QCOMPARE(verified.rows.first().first().toInt(), 7);
    QVERIFY(!tableExists(second, "chat_direct"));

    QVERIFY(QFile::remove(gatePath));
    tabs->setCurrentWidget(original);
    original->schema = "main";
    question->setPlainText("再次准备脚本");
    send->click();
    QTRY_VERIFY(!send->isVisible());
    setAgentPermission(policy, first, AgentPermission::ReadOnly);
    saveAgentPolicy(workspace, policy);
    QVERIFY(releaseReply());
    QTRY_VERIFY(send->isVisible() && assistant->findChildren<QFrame *>("aiSqlAction").size() == 3);
    auto *revokedCard = assistant->findChildren<QFrame *>("aiSqlAction").last();
    QFile prompt(directory.filePath("last-prompt"));
    QVERIFY(prompt.open(QIODevice::ReadOnly));
    const auto replay = prompt.readAll();
    QVERIFY(replay.contains(R"({"action":"write_review","state":"executed"})"));
    QVERIFY(replay.contains(R"({"action":"direct_execution","state":"executed"})"));
    auto *errorState = revokedCard->findChild<QLabel *>("aiSqlState");
    auto *errorIcon = revokedCard->findChild<QLabel *>("aiSqlStateIcon");
    auto *copyError = revokedCard->findChild<QPushButton *>("aiSqlCopyError");
    QVERIFY(errorState && errorIcon && copyError);
    QTRY_VERIFY(errorState->text().contains("缺少「数据读写」") && copyError->isVisible());
    QVERIFY(errorState->textInteractionFlags().testFlag(Qt::TextSelectableByMouse));
    QVERIFY(errorState->textInteractionFlags().testFlag(Qt::TextSelectableByKeyboard));
    QVERIFY(errorState->alignment().testFlag(Qt::AlignTop));
    QCOMPARE(errorIcon->geometry().top(), errorState->geometry().top());
    errorState->setSelection(0, errorState->text().size());
    QCOMPARE(errorState->selectedText(), errorState->text());
    copyError->click();
    QCOMPARE(QApplication::clipboard()->text(), errorState->text());
    auto *openDraft = revokedCard->findChild<QPushButton *>("aiOpenDraft");
    QVERIFY(openDraft && openDraft->isVisible() && openDraft->isEnabled());
    const auto oldTabCount = tabs->count();
    openDraft->click();
    QTRY_COMPARE(tabs->count(), oldTabCount + 1);
    auto *draft = qobject_cast<QueryPane *>(tabs->currentWidget());
    QVERIFY(draft);
    QCOMPARE(draft->editor->toPlainText(), directSql);
    QCOMPARE(draft->profileId, first.id);
    QCOMPARE(draft->database, first.database);
    QVERIFY(!draft->executing);
    tabs->setCurrentWidget(original);
    if (const auto path = qEnvironmentVariable("QUESAIL_AI_INLINE_CAPTURE"); !path.isEmpty())
        QVERIFY(revokedCard->grab().save(QDir(path).filePath("ai-inline-error.png")));
    QCOMPARE(agentReviews(workspace).size(), 1);

    setAgentPermission(policy, first, AgentPermission::FullAccess);
    saveAgentPolicy(workspace, policy);
    question->setPlainText("只解释，不执行 explain_fixture_only");
    send->click();
    QTRY_VERIFY(send->isVisible() && assistant->findChildren<QFrame *>("aiSqlAction").size() == 4);
    auto *example = assistant->findChildren<QFrame *>("aiSqlAction").last();
    QTRY_VERIFY(example->findChild<QLabel *>("aiSqlState")->text().startsWith("未执行"));
    QCOMPARE(example->findChild<QLabel *>("aiSqlTitle")->text(), QString("SQL 草稿"));
    QCOMPARE(example->findChild<QPlainTextEdit *>("aiSqlText")->toPlainText(), sampleSql + "\n\n" + extraSampleSql);
    auto *openExample = example->findChild<QPushButton *>("aiOpenDraft");
    QVERIFY(openExample);
    QTRY_VERIFY(openExample->isVisible() && openExample->isEnabled());
    openExample->click();
    auto *exampleTab = qobject_cast<QueryPane *>(tabs->currentWidget());
    QVERIFY(exampleTab && exampleTab != original);
    QCOMPARE(exampleTab->editor->toPlainText(), sampleSql + "\n\n" + extraSampleSql);
    QCOMPARE(exampleTab->profileId, first.id);
    QVERIFY(!tableExists(first, "chat_example"));
    QVERIFY(!tableExists(first, "chat_extra_example"));
    tabs->setCurrentWidget(original);

    QTimer confirmation;
    bool askedToConfirm = false;
    connect(&confirmation, &QTimer::timeout, &window, [&] {
        auto *dialog = window.findChild<quesail::ui::MessageDialog *>("confirmQuerySafety");
        if (dialog && dialog->isVisible()) {
            askedToConfirm = true;
            dialog->reject();
        }
    });
    confirmation.start(10);
    question->setPlainText("清空表 risk_fixture_only");
    send->click();
    QTRY_VERIFY(askedToConfirm);
    confirmation.stop();
    QTRY_VERIFY(send->isVisible() && assistant->findChildren<QFrame *>("aiSqlAction").size() == 5);
    auto *highRisk = assistant->findChildren<QFrame *>("aiSqlAction").last();
    QTRY_COMPARE(highRisk->findChild<QLabel *>("aiSqlState")->text(), QString("已取消"));
    QCOMPARE(connectDatabase(first)->execute("SELECT id FROM chat_direct", {}, cancellation()).rows.size(), 1);

    const auto rejected = submitScopedAgentReview(workspace, {second.id, second.database, {}},
                                                   {{"sql", "CREATE TABLE chat_rejected (id INTEGER);"}});
    QVERIFY2(bool(rejected), qPrintable(rejected.message));
    auto *tools = assistant->findChild<QPushButton *>("aiSessionTools");
    QVERIFY(tools);
    auto *toolMenu = tools->findChild<QMenu *>();
    QVERIFY(toolMenu);
    const auto actions = toolMenu->actions();
    const auto showPending = std::find_if(actions.cbegin(), actions.cend(), [](const auto *action) {
        return action->text() == "在对话中查看待审核 SQL";
    });
    QVERIFY(showPending != actions.cend());
    (*showPending)->trigger();
    const auto cards = assistant->findChildren<QFrame *>("aiSqlAction");
    QCOMPARE(cards.size(), 6);
    auto *rejectedCard = cards.last();
    QCOMPARE(statusImage(rejectedCard), pendingIcon);
    rejectedCard->findChild<QPushButton *>("aiSqlReject")->click();
    QTRY_COMPARE(rejectedCard->findChild<QLabel *>("aiSqlState")->text(), QString("已拒绝"));
    const auto rejectedIcon = statusImage(rejectedCard);
    QVERIFY(!rejectedIcon.isNull() && rejectedIcon != pendingIcon && rejectedIcon != executedIcon);
    QVERIFY(!tableExists(second, "chat_rejected"));

    auto *queryService = window.findChild<QueryService *>();
    auto *queryController = window.findChild<QuerySessionController *>();
    QVERIFY(queryService && queryController);
    QSignalSpy executions(queryService, &QueryService::completed);
    QSignalSpy popupErrors(queryController, &QuerySessionController::errorOccurred);
    const auto readIds = [&first] {
        return connectDatabase(first)->execute("SELECT id FROM chat_direct ORDER BY id", {}, cancellation());
    };

    question->setPlainText("执行故意失败的单条语句 fail_single_fixture_only");
    send->click();
    QTRY_COMPARE(executions.size(), 1);
    const auto singleFailure = executions.at(0).first().value<QueryOutcome>();
    QCOMPARE(singleFailure.failedStatement, 0);
    QCOMPARE(singleFailure.attemptedStatements, 1);
    QVERIFY(singleFailure.result.error.contains("no such table"));
    auto *singleCard = assistant->findChildren<QFrame *>("aiSqlAction").last();
    const auto *singleError = singleCard->findChild<QLabel *>("aiSqlState");
    QTRY_VERIFY(singleError->text().startsWith("执行失败 · 第 1 条 SQL"));
    QVERIFY(singleError->text().contains(singleFailure.result.error));
    singleCard->findChild<QPushButton *>("aiSqlCopyError")->click();
    QCOMPARE(QApplication::clipboard()->text(), singleError->text());
    auto *failedTab = qobject_cast<QueryPane *>(tabs->currentWidget());
    QVERIFY(failedTab);
    QVERIFY(failedTab->messages->toPlainText().contains("第 1 条语句失败"));
    QVERIFY(failedTab->messages->toPlainText().contains("chat_missing"));
    QCOMPARE(readIds().rows.size(), 1);

    question->setPlainText("执行第二条会失败的脚本 fail_batch_fixture_only");
    send->click();
    QTRY_COMPARE(executions.size(), 2);
    const auto batchFailure = executions.at(1).first().value<QueryOutcome>();
    QCOMPARE(batchFailure.failedStatement, 1);
    QCOMPARE(batchFailure.attemptedStatements, 2);
    QCOMPARE(batchFailure.transactionState, TransactionState::Idle);
    auto *batchCard = assistant->findChildren<QFrame *>("aiSqlAction").last();
    const auto *batchError = batchCard->findChild<QLabel *>("aiSqlState");
    QTRY_VERIFY(batchError->text().startsWith("执行失败 · 第 2 条 SQL"));
    QVERIFY(batchError->text().contains(batchFailure.result.error));
    auto *batchTab = qobject_cast<QueryPane *>(tabs->currentWidget());
    QVERIFY(batchTab && batchTab->autoCommit->isChecked());
    QVERIFY(batchTab->messages->toPlainText().contains("第 2 条语句失败"));
    const auto afterBatch = readIds();
    QVERIFY2(afterBatch.error.isEmpty(), qPrintable(afterBatch.error));
    QCOMPARE(afterBatch.rows.size(), 2);
    QCOMPARE(afterBatch.rows.at(0).at(0).toInt(), 7);
    QCOMPARE(afterBatch.rows.at(1).at(0).toInt(), 8);

    question->setPlainText("在本会话继续执行新语句 recover_fixture_only");
    send->click();
    QTRY_COMPARE(executions.size(), 3);
    const auto finished = executions.at(2).first().value<QueryOutcome>();
    QVERIFY2(finished.result.error.isEmpty(), qPrintable(finished.result.error));
    auto *recoveryCard = assistant->findChildren<QFrame *>("aiSqlAction").last();
    QTRY_COMPARE(recoveryCard->findChild<QLabel *>("aiSqlState")->text(), QString("已执行"));
    const auto afterRecovery = readIds();
    QCOMPARE(afterRecovery.rows.size(), 3);
    QCOMPARE(afterRecovery.rows.at(2).at(0).toInt(), 10);
    QFile recoveryPrompt(directory.filePath("last-prompt"));
    QVERIFY(recoveryPrompt.open(QIODevice::ReadOnly));
    QVERIFY(recoveryPrompt.readAll().contains(R"({"action":"direct_execution","state":"failed"})"));
    QCOMPARE(popupErrors.size(), 0);
    QCOMPARE(agentReviews(workspace).size(), 2);
}

void UiTest::aiTranscriptFoldsLongSqlAndUsesSavedDensity() {
    using namespace quesail;
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto workspace = localStorePath(directory.path());
    auto preferences = loadAiAssistantPreferences(workspace);
    QCOMPARE(preferences.density, AiChatDensity::Compact);
    QStringList lines;
    for (int i = 1; i <= 15; ++i)
        lines.append(QString("SELECT %1;").arg(i));
    const auto sql = lines.join('\n');
    const auto fenced = QString("```sql\n%1\n```").arg(sql);
    writeWorkspaceSecret(workspace, "ai-history-v2", QJsonDocument(QJsonArray{
        QJsonObject{{"session", "density-fixture"}, {"question", "Example"},
                    {"answer", "Read the results below.\n\n" + fenced}},
        QJsonObject{{"session", "density-fixture"}, {"question", "Direct SQL"},
                    {"answer", fenced}, {"directId", "fixture"}, {"directState", "executed"}}
    }).toJson());

    QHash<QString, AiProfileSecrets> secrets;
    AiAssistant assistant(directory.path(), [](bool) { return AiQueryContext{}; },
        [] { return QVector<ConnectionProfile>{}; },
        [](const auto &, const auto &, auto) { return false; }, [](const auto &) { return false; },
        [](const auto &) { return std::optional<ConnectionProfile>{}; }, secrets, [] {}, [] {}, nullptr);
    assistant.resize(650, 720);
    assistant.show();
    auto *response = assistant.findChild<QTextBrowser *>("aiResponse");
    QVERIFY(response);
    const auto link = [response](const QString &suffix) {
        for (auto block = response->document()->begin(); block.isValid(); block = block.next())
            for (auto fragment = block.begin(); !fragment.atEnd(); ++fragment) {
                const auto href = fragment.fragment().charFormat().anchorHref();
                if (href.endsWith(suffix)) return QUrl(href);
            }
        return QUrl{};
    };
    const auto previousClipboard = QApplication::clipboard()->text();
    const auto restoreClipboard = qScopeGuard([&] { QApplication::clipboard()->setText(previousClipboard); });
    QVERIFY(response->toPlainText().contains("SELECT 1;"));
    QVERIFY(!response->toPlainText().contains("SELECT 15;"));
    QVERIFY(!link("/fold").isEmpty());
    emit response->anchorClicked(link("/copy"));
    QCOMPARE(QApplication::clipboard()->text(), sql);
    emit response->anchorClicked(link("/fold"));
    QVERIFY(response->toPlainText().contains("SELECT 15;"));
    QVERIFY(response->toPlainText().contains("折叠 SQL"));

    qreal previousHeight = 0;
    for (const auto density : {AiChatDensity::Dense, AiChatDensity::Compact,
                               AiChatDensity::Medium, AiChatDensity::Relaxed}) {
        preferences.density = density;
        saveAiAssistantPreferences(workspace, preferences);
        QCOMPARE(loadAiAssistantPreferences(workspace).density, density);
        assistant.reloadModelSettings();
        const auto height = response->document()->begin().blockFormat().lineHeight();
        QVERIFY(height > previousHeight);
        previousHeight = height;
    }
    QVERIFY(response->toPlainText().contains("SELECT 15;"));
    emit response->anchorClicked(link("/fold"));
    QVERIFY(!response->toPlainText().contains("SELECT 15;"));

    auto *card = assistant.findChild<QFrame *>("aiSqlAction");
    QVERIFY(card);
    auto *preview = card->findChild<QPlainTextEdit *>("aiSqlText");
    auto *fold = card->findChild<QPushButton *>("aiSqlFold");
    QVERIFY(preview && fold);
    QVERIFY(!preview->toPlainText().contains("SELECT 15;"));
    card->findChild<QPushButton *>("aiSqlCopy")->click();
    QCOMPARE(QApplication::clipboard()->text(), sql);
    fold->click();
    QCOMPARE(preview->toPlainText(), sql);
    fold->click();
    QVERIFY(!preview->toPlainText().contains("SELECT 15;"));

    auto *schema = assistant.findChild<QCheckBox *>("aiIncludeSchema");
    auto *summary = assistant.findChild<QLabel *>("aiAttachmentSummary");
    QVERIFY(schema && summary);
    schema->setChecked(false);
    schema->setChecked(true);
    QVERIFY(!summary->text().contains("表结构"));
}

void UiTest::aiTranscriptCopiesOneSelectionAcrossTurns() {
    using namespace quesail;
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto turn = [](const QString &question, const QString &answer) {
        return QJsonObject{{"session", "copy-fixture"}, {"question", question}, {"answer", answer}};
    };
    writeWorkspaceSecret(localStorePath(directory.path()), "ai-history-v2", QJsonDocument(QJsonArray{
        turn("First question", "First **reply**"),
        turn("Second question", "Second reply")
    }).toJson());

    QHash<QString, AiProfileSecrets> secrets;
    AiAssistant assistant(directory.path(), [](bool) { return AiQueryContext{}; },
        [] { return QVector<ConnectionProfile>{}; },
        [](const auto &, const auto &, auto) { return false; }, [](const auto &) { return false; },
        [](const auto &) { return std::optional<ConnectionProfile>{}; }, secrets, [] {}, [] {}, nullptr);
    assistant.resize(640, 750);
    assistant.show();
    const auto questions = assistant.findChildren<QTextBrowser *>("aiAsked");
    const auto replies = assistant.findChildren<QTextBrowser *>("aiResponse");
    QCOMPARE(questions.size(), 2);
    QCOMPARE(replies.size(), 2);
    auto *transcript = assistant.findChild<QScrollArea *>("aiTranscript");
    QTRY_VERIFY(questions.front()->isVisible() && replies.back()->isVisible());
    QTRY_COMPARE(transcript->verticalScrollBar()->maximum(), 0);

    const auto precedingClipboard = QApplication::clipboard()->text();
    const auto restoreClipboard = qScopeGuard([&] { QApplication::clipboard()->setText(precedingClipboard); });
    const auto copyAcross = [&](QTextBrowser *from, QTextCursor start, QTextBrowser *to, QTextCursor end) {
        auto *surface = from->viewport();
        const auto press = from->cursorRect(start).center();
        const auto target = to->viewport()->mapToGlobal(to->cursorRect(end).center());
        const auto local = surface->mapFromGlobal(target);
        QTest::mousePress(surface, Qt::LeftButton, Qt::NoModifier, press);
        QMouseEvent move(QEvent::MouseMove, local, target, Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(surface, &move);
        QMouseEvent release(QEvent::MouseButtonRelease, local, target, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(surface, &release);
        QTest::keySequence(from, QKeySequence::Copy);
        return QApplication::clipboard()->text();
    };
    QTextCursor first(questions.front()->document()), last(replies.back()->document());
    last.movePosition(QTextCursor::End);
    const QString expected = "First question\n\nFirst reply\n\nSecond question\n\nSecond reply";
    QCOMPARE(copyAcross(questions.front(), first, replies.back(), last), expected);
    QCOMPARE(copyAcross(replies.back(), last, questions.front(), first), expected);
    QCOMPARE(questions.front()->extraSelections().size(), 1);
    QCOMPARE(replies.back()->extraSelections().size(), 1);
    QTest::mouseClick(replies.front()->viewport(), Qt::LeftButton, Qt::NoModifier,
                      replies.front()->cursorRect().center());
    QVERIFY(questions.front()->extraSelections().isEmpty());
    QVERIFY(replies.back()->extraSelections().isEmpty());

    assistant.findChild<QSplitter *>("aiComposerSplit")->setSizes({82, 650});
    auto *scroll = transcript->verticalScrollBar();
    QTRY_VERIFY(scroll->maximum() > 0);
    scroll->setValue(0);
    auto *surface = questions.front()->viewport();
    const auto edge = transcript->viewport()->mapToGlobal(QPoint(12, transcript->viewport()->height() - 3));
    QTest::mousePress(surface, Qt::LeftButton, Qt::NoModifier, questions.front()->cursorRect(first).center());
    QMouseEvent drag(QEvent::MouseMove, surface->mapFromGlobal(edge), edge,
                     Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(surface, &drag);
    QTRY_COMPARE(scroll->value(), scroll->maximum());
    QMouseEvent drop(QEvent::MouseButtonRelease, surface->mapFromGlobal(edge), edge,
                     Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(surface, &drop);
    QTest::keySequence(questions.front(), QKeySequence::Copy);
    QCOMPARE(QApplication::clipboard()->text(), expected);
}

void UiTest::aiComposerHidesPlaceholderDuringImeComposition() {
    using namespace quesail;
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    QHash<QString, AiProfileSecrets> secrets;
    AiAssistant assistant(directory.path(), [](bool) { return AiQueryContext{}; },
        [] { return QVector<ConnectionProfile>{}; },
        [](const auto &, const auto &, auto) { return false; }, [](const auto &) { return false; },
        [](const auto &) { return std::optional<ConnectionProfile>{}; }, secrets, [] {}, [] {}, nullptr);
    assistant.show();
    auto *question = assistant.findChild<QPlainTextEdit *>("aiQuestion");
    QVERIFY(question);
    question->setFocus();
    const auto hint = question->placeholderText();
    QVERIFY(!hint.isEmpty());

    QInputMethodEvent preedit(QStringLiteral("te"), {});
    QApplication::sendEvent(question, &preedit);
    QVERIFY(question->document()->isEmpty());
    QCOMPARE(question->textCursor().block().layout()->preeditAreaText(), QStringLiteral("te"));
    QVERIFY(question->placeholderText().isEmpty());

    QInputMethodEvent cancel;
    QApplication::sendEvent(question, &cancel);
    QVERIFY(question->toPlainText().isEmpty());
    QCOMPARE(question->placeholderText(), hint);

    QInputMethodEvent next(QStringLiteral("wen"), {});
    QApplication::sendEvent(question, &next);
    QVERIFY(question->placeholderText().isEmpty());
    QInputMethodEvent commit;
    commit.setCommitString(QStringLiteral("问"));
    QApplication::sendEvent(question, &commit);
    QCOMPARE(question->toPlainText(), QStringLiteral("问"));
    QCOMPARE(question->placeholderText(), hint);
    question->clear();
    QCOMPARE(question->placeholderText(), hint);
}

void UiTest::aiComposerUsesScopedMentionsAndSavedPreferences() {
    using namespace quesail;
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto workspace = localStorePath(dir.path());
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost));
    QByteArray received;
    connect(&server, &QTcpServer::newConnection, this, [&] {
        auto *request = server.nextPendingConnection();
        connect(request, &QTcpSocket::readyRead, &server, [&, request] { received += request->readAll(); });
    });
    AiProfile model;
    model.id = "loopback-ai";
    model.name = "AI fixture";
    model.endpoint = QString("http://127.0.0.1:%1/v1/chat/completions").arg(server.serverPort());
    model.model = "fixture";
    model.sendApiKey = false;
    saveAiProfiles(workspace, {{model}, model.id});
    AiAssistantPreferences prefs;
    prefs.sendResultPreview = true;
    prefs.globalPrompt = "fixture-global-instructions";
    prefs.templates = {{"Review SQL", "fixture-template-instructions"}};
    const auto skillRoot = dir.filePath("test-skills");
    QVERIFY(QDir().mkpath(QDir(skillRoot).filePath("compact-test-skill")));
    QFile skill(QDir(skillRoot).filePath("compact-test-skill/SKILL.md"));
    QVERIFY(skill.open(QIODevice::WriteOnly));
    QVERIFY(skill.write("---\nname: compact-test-skill\ndescription: Composer fixture\n---\nfixture-selected-skill\n") > 0);
    skill.close();
    prefs.useCustomSkillDirectory = true;
    prefs.skillDirectory = skillRoot;
    saveAiAssistantPreferences(workspace, prefs);

    auto metadata = std::make_shared<MetadataSnapshot>();
    metadata->verified = true;
    metadata->refreshedMs = QDateTime::currentMSecsSinceEpoch();
    MetadataObject table;
    table.kind = "table";
    table.schema = "public";
    table.name = "customers";
    table.columns.append(MetadataColumn{"customer_id", "integer"});
    auto other = table;
    other.schema = "restricted";
    other.name = "customers_private";
    metadata->objects = {table, other};
    AiQueryContext context;
    context.profileId = "fixture";
    context.profileName = "Demo";
    context.identity = "fixture-identity";
    context.database = "demo";
    context.schema = "public";
    context.result = {{"rows", QJsonArray{QJsonArray{"fixture-preview"}}}};
    QHash<QString, AiProfileSecrets> sessionSecrets;
    QMainWindow host;
    host.resize(540, 690);
    auto *assistant = new AiAssistant(dir.path(), [&](bool) { return context; }, [] { return QVector<ConnectionProfile>{}; },
        [](const auto &, const auto &, auto) { return false; }, [](const auto &) { return false; },
        [](const auto &) { return std::optional<ConnectionProfile>{}; }, sessionSecrets, [] {}, [] {}, &host);
    host.setCentralWidget(assistant);
    host.show();
    host.activateWindow();
    auto *question = assistant->findChild<QPlainTextEdit *>("aiQuestion");
    auto *modelPicker = assistant->findChild<QComboBox *>("aiActiveModel");
    QVERIFY(question && modelPicker);
    const auto manual = modelPicker->findText("手动输入模型 ID");
    QVERIFY(manual >= 0);
    QTimer::singleShot(0, assistant, [assistant] {
        auto *editor = assistant->findChild<QDialog *>("aiChatTextDialog");
        QVERIFY(editor);
        editor->findChild<QLineEdit *>("aiChatTextValue")->setText("fixture-temporary-model");
        editor->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save)->click();
    });
    QVERIFY(QMetaObject::invokeMethod(modelPicker, "activated", Qt::DirectConnection, Q_ARG(int, manual)));
    QCOMPARE(modelPicker->currentText(), QString("fixture-temporary-model"));
    QCOMPARE(loadAiProfiles(workspace).entries.front().model, QString("fixture"));
    QApplication::setActiveWindow(&host);
    question->setFocus();
    QTRY_VERIFY(question->hasFocus());
    question->insertPlainText("查看");
    QTest::keyClicks(question, "@cus");
    QListView *suggestions = nullptr;
    for (auto *widget : QApplication::allWidgets())
        if (widget->objectName() == "aiObjectSuggestions")
            suggestions = qobject_cast<QListView *>(widget);
    QVERIFY(suggestions);
    QVERIFY(!suggestions->isVisible());
    metadata->refreshedMs -= MetadataSnapshot::ttlMs;
    context.metadata = metadata;
    QTRY_VERIFY(suggestions->isVisible());
    QCOMPARE(suggestions->model()->rowCount(), 1);
    QCOMPARE(suggestions->model()->index(0, 0).data().toString(), QString("public.customers"));
    QTest::keyClick(question, Qt::Key_Return);
    QCOMPARE(question->toPlainText(), QString("查看@public.customers "));
    QVERIFY(assistant->findChild<QCheckBox *>("aiIncludeSchema")->isChecked());

    auto *templatePicker = assistant->findChild<QPushButton *>("aiTemplatePicker");
    auto *skillPicker = assistant->findChild<QPushButton *>("aiSkillPicker");
    auto *templates = assistant->findChild<QMenu *>("aiUsePromptTemplates");
    QVERIFY(templatePicker && skillPicker && templates);
    templatePicker->click();
    QVERIFY(templates->isVisible());
    QVERIFY(!templates->actions().isEmpty());
    templates->actions().front()->trigger();
    templates->hide();
    QVERIFY(templatePicker->property("active").toBool());
    QTimer::singleShot(0, assistant, [assistant] {
        auto *dialog = assistant->findChild<QDialog *>("aiSkillDialog");
        QVERIFY(dialog);
        const auto reject = qScopeGuard([dialog] { if (dialog->isVisible()) dialog->reject(); });
        auto *choices = dialog->findChild<QComboBox *>();
        const auto index = choices->findText("compact-test-skill", Qt::MatchStartsWith);
        QVERIFY(index >= 0);
        choices->setCurrentIndex(index);
        dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save)->click();
    });
    skillPicker->click();
    QVERIFY(skillPicker->property("active").toBool());
    assistant->findChild<QPushButton *>("aiSend")->click();
    QTRY_VERIFY(received.contains("fixture-template-instructions"));
    QVERIFY(received.contains("fixture-selected-skill"));
    QVERIFY(received.contains("fixture-global-instructions"));
    QVERIFY(received.contains("fixture-temporary-model"));
    QVERIFY(received.contains("fixture-preview"));
    QVERIFY(received.contains("customer_id"));
    QVERIFY(received.contains("cached"));
    QVERIFY(!received.contains("customers_private"));
    assistant->findChild<QPushButton *>("aiStop")->click();
}

void UiTest::aiComposerDiscoversAndSwitchesProviderModels() {
    using namespace quesail;
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost));
    QList<QByteArray> requests;
    connect(&server, &QTcpServer::newConnection, &server, [&] {
        auto *socket = server.nextPendingConnection();
        connect(socket, &QTcpSocket::readyRead, socket, [&, socket, request = QByteArray{}]() mutable {
            request += socket->readAll();
            if (!request.contains("\r\n\r\n")) return;
            requests.append(request);
            const QByteArray body = R"({"data":[{"id":"fixture-flash"},{"id":"fixture-pro"}]})";
            socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " +
                QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
            socket->disconnectFromHost();
        });
    });
    AiProfile apiProfile;
    apiProfile.id = "loopback-models";
    apiProfile.name = "Example API";
    apiProfile.endpoint = QString("http://127.0.0.1:%1/v1/chat/completions").arg(server.serverPort());
    apiProfile.model = "fixture-configured";
    apiProfile.sendApiKey = false;
    AiProfile cliProfile;
    cliProfile.id = "local-cli";
    cliProfile.name = "Local CLI";
    cliProfile.provider = AiProviderKind::Codex;
    const auto workspace = localStorePath(directory.path());
    saveAiProfiles(workspace, {{apiProfile, cliProfile}, apiProfile.id});

    QHash<QString, AiProfileSecrets> sessionSecrets;
    QMainWindow host;
    host.resize(540, 640);
    auto *assistant = new AiAssistant(directory.path(), [](bool) { return AiQueryContext{}; },
        [] { return QVector<ConnectionProfile>{}; }, [](const auto &, const auto &, auto) { return false; },
        [](const auto &) { return false; }, [](const auto &) { return std::optional<ConnectionProfile>{}; },
        sessionSecrets, [] {}, [] {}, &host);
    host.setCentralWidget(assistant);
    host.show();

    auto *picker = static_cast<quesail::ui::ContextSelect *>(assistant->findChild<QComboBox *>("aiActiveModel"));
    QVERIFY(picker);
    const auto *mode = assistant->findChild<QComboBox *>("aiMode");
    QVERIFY(mode);
    QVERIFY(mode->fontMetrics().height() <= assistant->fontMetrics().height());
    QVERIFY(picker->fontMetrics().height() <= assistant->fontMetrics().height());
    QCOMPARE(picker->currentText(), apiProfile.model);
    QVERIFY(requests.isEmpty());

    picker->showPopup();
    auto *popup = picker->findChild<QFrame *>("contextPickerPopup");
    QVERIFY(popup && popup->isVisible());
    auto *search = popup->findChild<QLineEdit *>("contextPickerSearch");
    auto *tree = popup->findChild<QTreeView *>("contextPickerTree");
    QVERIFY(search && tree);
    search->setText("fixture-pro");
    QTRY_VERIFY(picker->findText("fixture-pro") >= 0);
    QCOMPARE(tree->currentIndex().data().toString(), QString("fixture-pro"));
    QCOMPARE(requests.size(), 1);
    QVERIFY(requests.front().startsWith("GET /v1/models "));
    QCOMPARE(picker->currentText(), apiProfile.model);
    picker->hidePopup();
    picker->showPopup();
    QCOMPARE(tree->model()->rowCount(), 2);
    QCOMPARE(tree->model()->rowCount(tree->model()->index(0, 0)), 4);
    QCOMPARE(tree->model()->rowCount(tree->model()->index(1, 0)), 2);
    const auto *manage = popup->findChild<QPushButton *>("aiManageModels");
    QVERIFY(manage && manage->isVisible());
    if (const auto path = qEnvironmentVariable("QUESAIL_MODEL_PICKER_CAPTURE"); !path.isEmpty()) {
        QVERIFY(popup->grab().save(QDir(path).filePath("ai-model-picker.png")));
        QVERIFY(assistant->grab().save(QDir(path).filePath("ai-composer.png")));
    }

    search->setText("Example API");
    QCOMPARE(tree->model()->rowCount(), 1);
    QCOMPARE(tree->model()->rowCount(tree->model()->index(0, 0)), 4);
    search->setText("fixture-pro");
    QCOMPARE(tree->model()->rowCount(), 1);
    QCOMPARE(tree->model()->rowCount(tree->model()->index(0, 0)), 1);
    QTest::keyClick(search, Qt::Key_Return);
    QCOMPARE(picker->currentText(), QString("fixture-pro"));
    QCOMPARE(picker->currentData().toString(), apiProfile.id);
    QCOMPARE(loadAiProfiles(workspace).entries.front().model, apiProfile.model);

    picker->showPopup();
    QVERIFY(popup->isVisible());
    QTest::qWait(50);
    QCOMPARE(requests.size(), 1);
    picker->hidePopup();
}

void UiTest::aiModelsLiveInApplicationPreferences() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto workspace = quesail::localStorePath(directory.path());
    QTcpServer discovery;
    QVERIFY(discovery.listen(QHostAddress::LocalHost));
    QByteArray discoveryRequest;
    connect(&discovery, &QTcpServer::newConnection, this, [&] {
        auto *socket = discovery.nextPendingConnection();
        connect(socket, &QTcpSocket::readyRead, socket, [&, socket] {
            discoveryRequest += socket->readAll();
            if (!discoveryRequest.contains("\r\n\r\n")) return;
            const QByteArray body = R"({"data":[{"id":"updated"}]})";
            socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " +
                QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
            socket->disconnectFromHost();
        });
    });
    quesail::AiProfile original;
    original.id = "preferences-fixture";
    original.name = "本机模型服务";
    original.endpoint = QString("http://127.0.0.1:%1/v1/chat/completions").arg(discovery.serverPort());
    original.model = "before";
    auto second = original;
    second.id = "second-fixture";
    second.name = "团队模型网关";
    auto offline = original;
    offline.id = "offline-fixture";
    offline.name = "本机 Codex";
    offline.provider = quesail::AiProviderKind::Codex;
    offline.executable = directory.filePath("uninstalled-cli");
    quesail::saveAiProfiles(workspace, {{original, second, offline}, original.id});
    MainWindow window(directory.path(), nullptr, nullptr, false);
    window.show();
    window.findChild<QAction *>("menuAiAssistant")->trigger();
    auto *assistant = window.findChild<AiAssistant *>("aiAssistant");
    QVERIFY(assistant && !assistant->findChild<QPushButton *>("aiModelSettings"));
    const auto edit = [&](bool commit) {
        QTimer::singleShot(0, &window, [&window, &directory, &workspace, commit] {
            auto *dialog = window.findChild<QDialog *>("applicationSettings");
            QVERIFY(dialog);
            const auto reject = qScopeGuard([&] { if (dialog->isVisible()) dialog->reject(); });
            auto *categories = dialog->findChild<QListWidget *>("settingsCategories");
            QVERIFY(categories);
            QCOMPARE(categories->findItems("AI", Qt::MatchExactly).size(), 1);
            categories->setCurrentItem(categories->findItems("AI", Qt::MatchExactly).first());
            auto *page = dialog->findChild<QWidget *>("aiModelPreferences");
            QVERIFY(page && page->isVisible());
            auto *statementLimit = page->findChild<QSpinBox *>("aiSqlStatementLimit");
            auto *byteLimit = page->findChild<QSpinBox *>("aiSqlByteLimit");
            QVERIFY(statementLimit && byteLimit);
            QCOMPARE(statementLimit->value(), 12);
            QCOMPARE(byteLimit->value(), 12000);
            statementLimit->setValue(20);
            byteLimit->setValue(24000);
            auto *list = page->findChild<QTreeWidget *>("aiProfileList");
            QVERIFY(list && list->isVisible());
            QCOMPARE(list->topLevelItemCount(), 3);
            QCOMPARE(list->topLevelItem(0)->text(3), QString("当前"));
            if (const auto path = qEnvironmentVariable("QUESAIL_AI_PREFERENCES_CAPTURE"); !path.isEmpty()) {
                QCoreApplication::processEvents();
                QVERIFY(dialog->grab().save(QDir(path).filePath("ai-profiles.png")));
            }
            page->findChild<QPushButton *>("aiEditProfile")->click();
            auto *remember = page->findChild<QCheckBox *>("aiRememberCredentials");
            QVERIFY(remember && remember->isChecked());
            page->findChild<QLineEdit *>("aiApiKey")->setText("fixture-persisted-api-key");
            page->findChild<QComboBox *>("aiModel")->setEditText("updated");
            page->findChild<QComboBox *>("aiReasoningLevel")->setEditText("extra-high");
            page->findChild<QSpinBox *>("aiMaxRetries")->setValue(3);
            page->findChild<QComboBox *>("aiContextTokens")->setEditText("8192");
            page->findChild<QComboBox *>("aiOutputTokens")->setEditText("256");
            auto *modelEditor = page->findChild<QDialog *>("aiProfileEditor");
            QVERIFY(modelEditor && modelEditor->isVisible() && modelEditor->isModal());
            QTest::keyClick(modelEditor, Qt::Key_Escape);
            QVERIFY(modelEditor->isVisible());
            QVERIFY(!modelEditor->close());
            QVERIFY(modelEditor->isVisible());
            page->findChild<QPushButton *>(commit ? "aiFinishProfile" : "aiBackToProfiles")->click();
            QVERIFY(!modelEditor->isVisible());
            if (commit) {
                QCOMPARE(quesail::loadAiProfiles(workspace).entries.front().model, QString("updated"));
            }
            list->setCurrentItem(list->topLevelItem(1));
            page->findChild<QPushButton *>("aiMakeCurrentProfile")->click();
            page->findChild<QPushButton *>("aiEditProfile")->click();
            page->findChild<QComboBox *>("aiModel")->setEditText("second-updated");
            page->findChild<QLineEdit *>("aiApiKey")->setText("fixture-session-api-key");
            remember->setChecked(false);
            page->findChild<QPushButton *>(commit ? "aiFinishProfile" : "aiBackToProfiles")->click();
            auto *fontSize = page->findChild<QComboBox *>("aiChatFontSize");
            fontSize->setCurrentIndex(fontSize->findData(16));
            auto *density = page->findChild<QComboBox *>("aiChatDensity");
            QVERIFY(density);
            QCOMPARE(density->count(), 4);
            QCOMPARE(density->currentText(), QString("紧凑"));
            density->setCurrentIndex(density->findData(int(quesail::AiChatDensity::Relaxed)));
            page->findChild<QComboBox *>("aiDefaultMode")->setCurrentIndex(1);
            page->findChild<QCheckBox *>("aiSendResultPreview")->setChecked(true);
            page->findChild<QComboBox *>("aiDraftTarget")->setCurrentIndex(1);
            page->findChild<QCheckBox *>("aiCustomSkillDirectory")->setChecked(true);
            page->findChild<QLineEdit *>("aiSkillDirectory")->setText(directory.path());
            page->findChild<QCheckBox *>("aiAutoSkills")->setChecked(true);
            page->findChild<QSpinBox *>("aiGlobalRetries")->setValue(5);
            page->findChild<QPlainTextEdit *>("aiGlobalPrompt")->setPlainText("请使用明确的表别名。");
            QTimer::singleShot(0, dialog, [dialog] {
                auto *editor = dialog->findChild<QDialog *>("aiPromptTemplateEditor");
                QVERIFY(editor);
                auto rejectTemplate = qScopeGuard([editor] { if (editor->isVisible()) editor->reject(); });
                editor->findChild<QLineEdit *>("aiPromptTemplateName")->setText("审阅查询");
                editor->findChild<QPlainTextEdit *>("aiPromptTemplateBody")->setPlainText("检查索引的使用情况。");
                editor->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save)->click();
            });
            page->findChild<QPushButton *>("aiAddPromptTemplate")->click();
            QCOMPARE(page->findChild<QListWidget *>("aiPromptTemplates")->item(0)->text(), QString("审阅查询"));
            if (commit) {
                if (const auto path = qEnvironmentVariable("QUESAIL_AI_PREFERENCES_CAPTURE"); !path.isEmpty()) {
                    auto *field = page->findChild<QPlainTextEdit *>("aiGlobalPrompt");
                    for (auto *parent = field->parentWidget(); parent; parent = parent->parentWidget()) {
                        if (auto *scroll = qobject_cast<QScrollArea *>(parent)) {
                            scroll->ensureWidgetVisible(field);
                            break;
                        }
                    }
                    QCoreApplication::processEvents();
                    QVERIFY(dialog->grab().save(QDir(path).filePath("ai-assistant-preferences.png")));
                }
            }
            dialog->findChild<QDialogButtonBox *>()->button(commit ? QDialogButtonBox::Save : QDialogButtonBox::Cancel)->click();
        });
        window.findChild<QAction *>("applicationSettingsAction")->trigger();
    };
    edit(false);
    QCOMPARE(quesail::loadAiProfiles(workspace).entries.front().model, QString("before"));
    QVERIFY(quesail::loadAiProfileSecrets(workspace, original).key.isEmpty());
    QVERIFY(!quesail::loadAiAssistantPreferences(workspace).sendResultPreview);
    edit(true);
    const auto preferences = quesail::loadAiAssistantPreferences(workspace);
    QVERIFY(preferences.sendResultPreview && preferences.autoSkills && preferences.useCustomSkillDirectory);
    QCOMPARE(preferences.draftTarget, quesail::AiDraftTarget::MatchingEditor);
    QCOMPARE(preferences.density, quesail::AiChatDensity::Relaxed);
    QCOMPARE(preferences.skillDirectory, directory.path());
    QCOMPARE(preferences.maxRetries.value_or(-1), 5);
    QCOMPARE(preferences.sqlStatementLimit, 20);
    QCOMPARE(preferences.sqlByteLimit, 24000);
    QCOMPARE(preferences.globalPrompt, QString("请使用明确的表别名。"));
    QCOMPARE(preferences.templates.value("审阅查询").toString(), QString("检查索引的使用情况。"));
    const auto saved = quesail::loadAiProfiles(workspace).entries.front();
    QCOMPARE(saved.model, QString("updated"));
    QCOMPARE(saved.maxRetries, 3);
    QCOMPARE(saved.reasoning, QString("extra-high"));
    QCOMPARE(saved.contextTokens, 8192);
    QCOMPARE(saved.outputTokens, 256);
    QCOMPARE(quesail::loadAiProfileSecrets(workspace, saved).key, QByteArray("fixture-persisted-api-key"));
    QVERIFY(quesail::loadAiProfileSecrets(workspace, second).key.isEmpty());
    QCOMPARE(quesail::loadAiProfiles(workspace).entries.at(1).model, QString("second-updated"));
    QCOMPARE(quesail::loadAiProfiles(workspace).entries.at(2).executable, offline.executable);
    QCOMPARE(assistant->findChild<QComboBox *>("aiActiveModel")->currentData().toString(), second.id);
    QCOMPARE(assistant->findChild<QPlainTextEdit *>("aiQuestion")->font().pointSize(), 16);
    assistant->findChild<QPushButton *>("aiNewChat")->click();
    QCOMPARE(assistant->findChild<QComboBox *>("aiMode")->currentData().toString(), QString("agent"));

    window.hide();
    MainWindow reopened(directory.path(), nullptr, nullptr, false);
    reopened.show();
    discoveryRequest.clear();
    QTimer::singleShot(0, &reopened, [&] {
        auto *dialog = reopened.findChild<QDialog *>("applicationSettings");
        QVERIFY(dialog);
        const auto closeSettings = qScopeGuard([dialog] { dialog->reject(); });
        dialog->findChild<QListWidget *>("settingsCategories")->setCurrentRow(aiSettingsCategory);
        auto *list = dialog->findChild<QTreeWidget *>("aiProfileList");
        list->setCurrentItem(list->topLevelItem(0));
        dialog->findChild<QPushButton *>("aiEditProfile")->click();
        const auto cancel = qScopeGuard([dialog] { dialog->findChild<QPushButton *>("aiBackToProfiles")->click(); });
        auto *key = dialog->findChild<QLineEdit *>("aiApiKey");
        QVERIFY(key->text().isEmpty());
        QVERIFY(key->placeholderText().contains("已加密保存"));
        dialog->findChild<QPushButton *>("aiDiscoverModels")->click();
        QTRY_VERIFY(discoveryRequest.contains("fixture-persisted-api-key"));
    });
    reopened.findChild<QAction *>("applicationSettingsAction")->trigger();
}

void UiTest::mcpConnectionManagementUsesGlobalPermission() {
    using namespace quesail;
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto store = localStorePath(directory.path());
    const auto file = quesail::test::sqliteFixture(directory.path());
    ConnectionProfile original;
    original.id = "private-source";
    original.name = "Private source";
    original.driver = DatabaseKind::SQLite;
    original.database = file;
    original.advanced.initialSql = "SELECT 99";
    ProfileStore(store).save({original});
    AgentPreferences prefs;
    prefs.desktopControls = true;
    saveAgentPreferences(store, prefs);
    QJsonObject policy;
    setAgentPermission(policy, original, AgentPermission::FullAccess);
    const auto grant = [&](AgentPermission permission) {
        setAgentDefaultPermission(policy, permission);
        saveAgentPolicy(store, policy);
    };
    MainWindow window(directory.path(), nullptr, nullptr, false);
    const auto add = [&] {
        return window.runAgentConnectionAction("quesail_add_connection",
            {{"name", "Added fixture"}, {"driver", "sqlite"}, {"database", file}});
    };
    const auto erase = [&](const QString &id) {
        return window.runAgentConnectionAction("quesail_delete_connection", {{"connection", id}});
    };
    const auto error = [](const QJsonObject &reply) { return reply.value("error").toObject().value("code").toString(); };
    grant(AgentPermission::ReadOnly);
    QCOMPARE(error(add()), QString("ACCESS_DENIED"));
    QCOMPARE(error(erase(original.id)), QString("ACCESS_DENIED"));
    grant(AgentPermission::DataWrite);
    const auto added = add();
    QCOMPARE(added.value("state").toString(), QString("created"));
    const auto id = added.value("connection").toString();
    QVERIFY(!id.isEmpty());
    const auto copied = window.runAgentConnectionAction("quesail_duplicate_connection", {{"connection", original.id}});
    QCOMPARE(copied.value("state").toString(), QString("duplicated"));
    const auto profiles = ProfileStore(store).load();
    const auto copyId = copied.value("connection").toString();
    const auto copy = std::find_if(profiles.cbegin(), profiles.cend(), [&](const auto &p) { return p.id == copyId; });
    QVERIFY(copy != profiles.cend());
    QVERIFY(copy->advanced.initialSql.isEmpty());
    QVERIFY(!copy->savePassword);
    QCOMPARE(copy->credentialSource, CredentialSource::Prompt);
    QCOMPARE(error(erase(id)), QString("ACCESS_DENIED"));
    grant(AgentPermission::FullAccess);
    auto *tabs = window.findChild<QTabWidget *>("queryTabs");
    auto *query = qobject_cast<QueryPane *>(tabs->currentWidget());
    QVERIFY(query);
    const auto previous = query->profileId;
    query->profileId = id;
    query->editor->setPlainText("SELECT 1");
    query->editor->document()->setModified(true);
    QCOMPARE(error(erase(id)), QString("CONNECTION_BUSY"));
    query->profileId = previous;
    QCOMPARE(erase(id).value("state").toString(), QString("deleted"));
    QCOMPARE(error(erase(id)), QString("CONNECTION_NOT_FOUND"));
    QVERIFY(QFileInfo::exists(file));
    const auto remaining = ProfileStore(store).load();
    QVERIFY(std::none_of(remaining.cbegin(), remaining.cend(), [&](const auto &entry) { return entry.id == id; }));
}

void UiTest::mcpPreferencesShowAndSaveCapabilities() {
    using namespace quesail;
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto workspace = localStorePath(dir.path());
    ConnectionProfile connection;
    connection.id = "preferences-fixture";
    connection.name = "本地示例";
    connection.driver = DatabaseKind::SQLite;
    connection.database = quesail::test::sqliteFixture(dir.path());
    auto ocean = connection;
    ocean.id = "oceanbase-fixture";
    ocean.name = "OceanBase fixture";
    ocean.driver = DatabaseKind::OceanBase;
    ocean.database = "test";
    auto oracle = ocean;
    oracle.id = "oceanbase-oracle-fixture";
    oracle.name = "OceanBase Oracle fixture";
    oracle.driver = DatabaseKind::OceanBaseOracle;
    QVector<ConnectionProfile> profiles{connection, ocean, oracle};
    for (int index = 0; index < 12; ++index) {
        auto extra = ocean;
        extra.id = QString("scroll-fixture-%1").arg(index);
        extra.name = QString("滚动测试 %1").arg(index);
        profiles.append(extra);
    }
    ProfileStore(workspace).save(profiles);
    MainWindow window(dir.path(), nullptr, nullptr, false);
    window.show();
    QTimer::singleShot(0, &window, [&] {
        auto *dialog = window.findChild<QDialog *>("applicationSettings");
        QVERIFY(dialog);
        const auto reject = qScopeGuard([&] { if (dialog->isVisible()) dialog->reject(); });
        auto *categories = dialog->findChild<QListWidget *>("settingsCategories");
        categories->setCurrentRow(mcpSettingsCategory);
        auto *tabs = dialog->findChild<QTabWidget *>("mcpSettingsTabs");
        QVERIFY(tabs && tabs->isVisible());
        QCOMPARE(tabs->count(), 3);
        auto *clients = tabs->findChild<QComboBox *>("mcpClientFormat");
        clients->setCurrentIndex(2);
        const auto config = QJsonDocument::fromJson(tabs->findChild<QPlainTextEdit *>("mcpConfigPreview")->toPlainText().toUtf8()).object();
        QCOMPARE(config.value("servers").toObject().value("quesail").toObject().value("type").toString(), QString("stdio"));
        clients->setCurrentIndex(3);
        const auto codex = tabs->findChild<QPlainTextEdit *>("mcpConfigPreview")->toPlainText();
        QVERIFY(codex.contains("[mcp_servers.quesail]") && codex.contains("quesail-cli"));
        tabs->findChild<QSpinBox *>("mcpQueryTimeout")->setValue(25);
        auto *statementLimit = tabs->findChild<QSpinBox *>("mcpQueryStatementLimit");
        QVERIFY(statementLimit);
        QCOMPARE(statementLimit->value(), 1);
        statementLimit->setValue(4);
        if (const auto path = qEnvironmentVariable("QUESAIL_AI_PREFERENCES_CAPTURE"); !path.isEmpty()) {
            QCoreApplication::processEvents();
            QVERIFY(dialog->grab().save(QDir(path).filePath("mcp-preferences.png")));
        }
        tabs->setCurrentIndex(1);
        auto *searchTools = tabs->findChild<QLineEdit *>("mcpCapabilitySearch");
        auto *toolCategories = tabs->findChild<QListWidget *>("mcpCapabilityCategories");
        QVERIFY(searchTools && toolCategories);
        auto *limits = tabs->findChild<QLabel *>("mcpSqlLimits");
        QVERIFY(limits && limits->text().contains("200 条") && limits->text().contains("12 条"));
        toolCategories->setCurrentRow(1);
        auto *disableCategory = tabs->findChild<QPushButton *>("mcpDisableCategory");
        auto *enableCategory = tabs->findChild<QPushButton *>("mcpEnableCategory");
        QVERIFY(disableCategory && enableCategory && disableCategory->isVisible());
        disableCategory->click();
        QVERIFY(enableCategory->isEnabled() && !disableCategory->isEnabled());
        enableCategory->click();
        QVERIFY(!enableCategory->isEnabled());
        toolCategories->setCurrentRow(0);
        if (const auto path = qEnvironmentVariable("QUESAIL_AI_PREFERENCES_CAPTURE"); !path.isEmpty()) {
            QCoreApplication::processEvents();
            QVERIFY(dialog->grab().save(QDir(path).filePath("mcp-capabilities.png")));
        }
        searchTools->setText("quesail_query");
        QFrame *sqlCard = nullptr;
        for (auto *card : tabs->currentWidget()->findChildren<QFrame *>()) {
            if (card->property("toolSet").toString() == "SQL 查询") sqlCard = card;
            else if (card->property("toolSet").isValid()) QVERIFY(card->isHidden());
        }
        QVERIFY(sqlCard && sqlCard->isVisible());
        auto *groupToggle = sqlCard->findChild<QCheckBox *>("mcpToolSetToggle");
        QVERIFY(groupToggle && groupToggle->isChecked());
        groupToggle->click();
        auto *enabledOnly = tabs->findChild<QCheckBox *>("mcpEnabledOnly");
        enabledOnly->setChecked(true);
        QVERIFY(sqlCard->isHidden());
        enabledOnly->setChecked(false);
        QVERIFY(sqlCard->isVisible());
        groupToggle->click();
        QTimer::singleShot(0, dialog, [&] {
            auto *detail = dialog->findChild<QDialog *>("mcpToolSetDetails");
            QVERIFY(detail && detail->isVisible());
            const auto closeDetail = qScopeGuard([&] { detail->accept(); });
            const auto switches = detail->findChildren<QCheckBox *>("mcpIndividualTool");
            QCOMPARE(switches.size(), 5);
            for (auto *tool : switches) {
                QVERIFY(tool->isChecked());
                if (tool->property("toolId").toString() == "quesail_query") tool->click();
            }
            auto *apply = detail->findChild<QPushButton *>("mcpApplyToolSet");
            QVERIFY(apply && apply->isEnabled());
            for (auto *disclosure : detail->findChildren<QToolButton *>("mcpToolDisclosure")) {
                QCOMPARE(disclosure->iconSize(), QSize(13, 13));
                QCOMPARE(disclosure->arrowType(), Qt::NoArrow);
                if (disclosure->property("toolId").toString() == "quesail_query") {
                    const auto collapsed = disclosure->icon().cacheKey();
                    disclosure->click();
                    QVERIFY(disclosure->icon().cacheKey() != collapsed);
                    QCOMPARE(disclosure->iconSize(), QSize(13, 13));
                }
            }
            bool showsLimit = false, showsSession = false;
            for (const auto *text : detail->findChildren<QLabel *>()) {
                showsLimit |= text->isVisible() && text->text().contains("最多 1 条只读 SQL");
                showsSession |= text->isVisible() && text->text() == "session";
            }
            QVERIFY(showsLimit && showsSession);
            if (const auto path = qEnvironmentVariable("QUESAIL_AI_PREFERENCES_CAPTURE"); !path.isEmpty()) {
                QCoreApplication::processEvents();
                QVERIFY(detail->grab().save(QDir(path).filePath("mcp-tool-details.png")));
            }
            detail->findChild<QTabWidget *>()->setCurrentIndex(1);
            auto *coverage = detail->findChild<QTreeWidget *>("mcpCoverageList");
            auto *filter = detail->findChild<QLineEdit *>("mcpCoverageSearch");
            auto *toolFilter = detail->findChild<QComboBox *>("mcpCoverageTool");
            auto *savedOnly = detail->findChild<QCheckBox *>("mcpCoverageSavedOnly");
            QVERIFY(coverage && filter && toolFilter && savedOnly);
            const auto driverKeys = [&] {
                QStringList keys;
                for (QTreeWidgetItemIterator item(coverage); *item; ++item) {
                    const auto key = (*item)->data(0, Qt::UserRole).toString();
                    if (!key.isEmpty()) keys.append(key);
                }
                return keys;
            };
            filter->setText("sqlite");
            QCOMPARE(driverKeys(), QStringList{"sqlite"});
            filter->setText("oceanbase");
            QVERIFY(driverKeys().contains("oceanbase") && driverKeys().contains("oceanbase-oracle"));
            filter->clear();
            toolFilter->setCurrentIndex(toolFilter->findData("quesail_query"));
            QVERIFY(driverKeys().contains("sqlite") && driverKeys().contains("highgo"));
            savedOnly->setChecked(true);
            const auto savedKeys = driverKeys();
            QVERIFY(savedKeys.contains("sqlite") && savedKeys.contains("oceanbase") && savedKeys.contains("oceanbase-oracle"));
            QVERIFY(!savedKeys.contains("highgo"));
            savedOnly->setChecked(false);
            toolFilter->setCurrentIndex(0);
            if (const auto path = qEnvironmentVariable("QUESAIL_AI_PREFERENCES_CAPTURE"); !path.isEmpty()) {
                QCoreApplication::processEvents();
                QVERIFY(detail->grab().save(QDir(path).filePath("mcp-coverage.png")));
            }
        });
        sqlCard->findChild<QPushButton *>("mcpCapabilityDetails")->click();
        QVERIFY(sqlCard->findChild<QLabel *>("mcpCapabilityCount")->text().contains("4 / 5"));
        QVERIFY(!loadAgentPreferences(workspace).disabledTools.contains("quesail_query"));
        QTimer::singleShot(0, dialog, [&] {
            auto *detail = dialog->findChild<QDialog *>("mcpToolSetDetails");
            QVERIFY(detail && detail->isVisible());
            const auto closeDetail = qScopeGuard([&] { detail->accept(); });
            auto *apply = detail->findChild<QPushButton *>("mcpApplyToolSet");
            QVERIFY(apply && apply->isEnabled());
            apply->click();
            QVERIFY(!apply->isEnabled());
            const auto stored = loadAgentPreferences(workspace);
            QVERIFY(stored.disabledTools.contains("quesail_query"));
            QCOMPARE(stored.queryTimeoutSeconds, 10);
            QCOMPARE(stored.queryStatementLimit, 1);
        });
        sqlCard->findChild<QPushButton *>("mcpCapabilityDetails")->click();
        searchTools->setText("COMMENT ON");
        QFrame *reviewCard = nullptr;
        for (auto *card : tabs->currentWidget()->findChildren<QFrame *>())
            if (card->property("toolSet").toString() == "SQL 审核") reviewCard = card;
        QVERIFY(reviewCard && reviewCard->isVisible() && sqlCard->isHidden());
        QTimer::singleShot(0, dialog, [&] {
            auto *detail = dialog->findChild<QDialog *>("mcpToolSetDetails");
            QVERIFY(detail && detail->isVisible());
            const auto closeDetail = qScopeGuard([&] { detail->accept(); });
            for (auto *disclosure : detail->findChildren<QToolButton *>("mcpToolDisclosure"))
                if (disclosure->property("toolId").toString() == "quesail_propose_sql") disclosure->click();
            const auto labels = detail->findChildren<QLabel *>();
            QVERIFY(std::any_of(labels.cbegin(), labels.cend(), [](const QLabel *text) {
                return text->isVisible() && text->text().contains("瀚高 HighGo 的「完全访问」") &&
                       text->text().contains("COMMENT ON") && text->text().contains("ALTER SEQUENCE");
            }));
        });
        reviewCard->findChild<QPushButton *>("mcpCapabilityDetails")->click();
        tabs->setCurrentIndex(2);
        auto *defaultPermission = tabs->currentWidget()->findChild<QButtonGroup *>("mcpDefaultPermission");
        auto *defaultScope = tabs->currentWidget()->findChild<QComboBox *>("mcpDefaultDatabaseScope");
        auto *overridePermission = tabs->currentWidget()->findChild<QComboBox *>("mcpConnectionPermission");
        auto *driverIcon = tabs->currentWidget()->findChild<QLabel *>("mcpConnectionDriverIcon");
        QVERIFY(defaultPermission && defaultScope && overridePermission && driverIcon);
        QCOMPARE(defaultScope->currentText(), QString("所有数据库"));
        QCOMPARE(overridePermission->currentData().toInt(), int(AgentPermission::Inherit));
        QCOMPARE(driverIcon->pixmap().toImage(), quesail::ui::databaseIcon(connection.driver).pixmap(22, 22).toImage());
        defaultPermission->button(int(AgentPermission::DataWrite))->click();
        auto *guide = tabs->currentWidget()->findChild<QToolButton *>("mcpPermissionGuide");
        QVERIFY(guide && !guide->isChecked());
        QCOMPARE(guide->iconSize(), QSize(13, 13));
        const auto collapsedIcon = guide->icon().cacheKey();
        guide->click();
        QVERIFY(guide->isChecked());
        QVERIFY(guide->icon().cacheKey() != collapsedIcon);
        QVERIFY(tabs->currentWidget()->findChild<QWidget *>("mcpPermissionMatrix")->isVisible());
        for (auto *select : tabs->currentWidget()->findChildren<QComboBox *>("mcpConnectionPermission")) {
            const auto *effective = select->parentWidget()->findChild<QLabel *>("mcpEffectivePermission");
            QVERIFY(effective);
            if (select->accessibleName().startsWith(ocean.name)) {
                auto *scope = select->parentWidget()->findChild<QPushButton *>("mcpConnectionDatabaseScope");
                QVERIFY(scope && scope->isVisible());
                QVERIFY(scope->height() >= 24);
                QVERIFY(scope->geometry().right() < select->geometry().left());
                QVERIFY(select->findData(int(AgentPermission::FullAccess)) >= 0);
                QVERIFY(effective->text().contains("全局继承「数据读写」 · 生效「数据读写」"));
                QVERIFY(effective->text().endsWith("所有数据库"));
                defaultScope->setCurrentIndex(defaultScope->findData(false));
                QVERIFY(effective->text().endsWith("连接默认数据库"));
                defaultScope->setCurrentIndex(defaultScope->findData(true));
            }
            if (select->accessibleName().startsWith(oracle.name)) {
                QVERIFY(select->findData(int(AgentPermission::FullAccess)) >= 0);
                QVERIFY(effective->text().contains("全局继承「数据读写」 · 生效「数据读写」"));
            }
        }
        auto *scroll = qobject_cast<QScrollArea *>(tabs->currentWidget());
        QVERIFY(scroll);
        auto *filters = scroll->findChild<QFrame *>("mcpPermissionFilters");
        QVERIFY(filters);
        auto *search = filters->findChild<QLineEdit *>("mcpConnectionAuthorizationSearch");
        auto *onlyAllowed = filters->findChild<QCheckBox *>("mcpAuthorizedConnectionsOnly");
        QVERIFY(search && onlyAllowed);
        auto *scrollBar = scroll->verticalScrollBar();
        QTRY_VERIFY(filters->y() > 0 && scrollBar->maximum() > filters->y() + 40);
        const int filterOffset = filters->y();
        scrollBar->setValue(filterOffset / 2);
        QCOMPARE(filters->y(), filterOffset - scrollBar->value());
        scrollBar->setValue(filterOffset + 20);
        QCOMPARE(filters->y(), 0);
        scrollBar->setValue(scrollBar->maximum());
        QCOMPARE(filters->y(), 0);
        QVERIFY(filters->rect().contains(onlyAllowed->geometry()));
        {
            const QString prevTheme = quesail::currentThemeId();
            const auto guardTheme = qScopeGuard([&] {
                quesail::ui::setCurrentThemeId(prevTheme);
                quesail::ui::notifyThemeRefreshes();
            });
            quesail::ui::setCurrentThemeId(QStringLiteral("dark"));
            quesail::ui::notifyThemeRefreshes();
            const auto darkColors = quesail::activeThemeSpec().colors;
            for (auto *btn : defaultPermission->buttons()) {
                const QString css = btn->styleSheet();
                QVERIFY(!css.contains(QLatin1String("#fff"), Qt::CaseInsensitive));
                QVERIFY(css.contains(darkColors.bgSurface, Qt::CaseInsensitive));
            }
            QVERIFY(!filters->styleSheet().contains(QLatin1String("#fbfcfe"), Qt::CaseInsensitive));
            QVERIFY(filters->styleSheet().contains(darkColors.bgCanvas, Qt::CaseInsensitive));
        }
        if (const auto path = qEnvironmentVariable("QUESAIL_AI_PREFERENCES_CAPTURE"); !path.isEmpty()) {
            QCoreApplication::processEvents();
            QVERIFY(dialog->grab().save(QDir(path).filePath("mcp-permissions-sticky.png")));
        }
        search->setText(ocean.name);
        for (auto *select : tabs->currentWidget()->findChildren<QComboBox *>("mcpConnectionPermission"))
            QCOMPARE(!select->parentWidget()->isHidden(), select->accessibleName().startsWith(ocean.name));
        search->clear();
        scrollBar->setValue(0);
        QTRY_VERIFY(filters->y() > 0);
        for (auto *select : tabs->currentWidget()->findChildren<QComboBox *>())
            if (select->accessibleName().startsWith(connection.name)) select->setCurrentIndex(select->findData(int(AgentPermission::ReadOnly)));
        if (const auto path = qEnvironmentVariable("QUESAIL_AI_PREFERENCES_CAPTURE"); !path.isEmpty()) {
            QCoreApplication::processEvents();
            QVERIFY(dialog->grab().save(QDir(path).filePath("mcp-permissions.png")));
        }
        dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save)->click();
    });
    window.findChild<QAction *>("applicationSettingsAction")->trigger();
    QCOMPARE(loadAgentPreferences(workspace).queryTimeoutSeconds, 25);
    QCOMPARE(loadAgentPreferences(workspace).queryStatementLimit, 4);
    QVERIFY(loadAgentPreferences(workspace).disabledTools.contains("quesail_query"));
    QCOMPARE(agentDefaultPermission(loadAgentPolicy(workspace)), AgentPermission::DataWrite);
    QVERIFY(agentDefaultAllDatabases(loadAgentPolicy(workspace)));
    QCOMPARE(agentPermission(loadAgentPolicy(workspace), connection), AgentPermission::ReadOnly);
}

void UiTest::aiAuthorizationShortcutOpensTheOriginalDatabasePermissions() {
    using namespace quesail;
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto workspace = localStorePath(directory.path());
    ConnectionProfile first;
    first.id = "authorization-original";
    first.name = "原连接";
    first.driver = DatabaseKind::PostgreSQL;
    first.host = "127.0.0.1";
    first.database = "postgres";
    auto second = first;
    second.id = "authorization-other";
    second.name = "当前标签页连接";
    second.database = "another_db";
    ProfileStore(workspace).save({first, second});
    QJsonObject policy;
    setAgentPermission(policy, first, AgentPermission::ReadOnly);
    setAgentPermission(policy, second, AgentPermission::ReadOnly);
    saveAgentPolicy(workspace, policy);
    AiProfile model;
    model.id = "authorization-model";
    model.name = "Authorization test";
    model.model = "test";
    model.endpoint = "http://127.0.0.1:1/v1";
    saveAiProfiles(workspace, {{model}, model.id});

    MainWindow window(directory.path(), nullptr, nullptr, false);
    window.resize(1200, 800);
    window.show();
    auto *tabs = window.findChild<QTabWidget *>("queryTabs");
    auto *pane = qobject_cast<QueryPane *>(tabs->currentWidget());
    QVERIFY(pane);
    const QString targetDatabase = "warehouse";
    pane->profileId = first.id;
    pane->database = targetDatabase;
    window.findChild<QAction *>("menuAiAssistant")->trigger();
    auto *assistant = window.findChild<AiAssistant *>("aiAssistant");
    QVERIFY(assistant && assistant->isVisible());
    assistant->findChild<QCheckBox *>("aiIncludeSchema")->setChecked(false);
    auto *mode = assistant->findChild<QComboBox *>("aiMode");
    auto *question = assistant->findChild<QPlainTextEdit *>("aiQuestion");
    auto *send = assistant->findChild<QPushButton *>("aiSend");
    auto *status = assistant->findChild<QLabel *>("aiStatus");
    QVERIFY(status);
    QVERIFY(!assistant->findChild<QPushButton *>("aiConfigureAuthorization"));
    QVERIFY(mode->findData("agent/direct") >= 0);
    mode->setCurrentIndex(mode->findData("agent/direct"));
    question->setPlainText("生成表");
    send->click();
    QVERIFY(status->text().startsWith("直接执行需要"));
    QCOMPARE(status->textFormat(), Qt::RichText);
    QVERIFY(status->text().contains("<a href=\"data-write\">数据读写</a>"));
    QVERIFY(status->text().contains("<a href=\"full-access\">完全访问</a>"));

    pane->profileId = second.id;
    pane->database = second.database;
    assistant->refreshContext();
    bool reachedConnection = false;
    QTimer::singleShot(0, &window, [&] {
        auto *dialog = window.findChild<QDialog *>("applicationSettings");
        QVERIFY(dialog);
        const auto reject = qScopeGuard([&] { if (dialog->isVisible()) dialog->reject(); });
        QCOMPARE(dialog->findChild<QListWidget *>("settingsCategories")->currentRow(), mcpSettingsCategory);
        auto *mcpTabs = dialog->findChild<QTabWidget *>("mcpSettingsTabs");
        QCOMPARE(mcpTabs->tabText(mcpTabs->currentIndex()), QString("连接授权"));
        const auto *defaultScope = mcpTabs->currentWidget()->findChild<QComboBox *>("mcpDefaultDatabaseScope");
        QVERIFY(defaultScope);
        QCOMPARE(defaultScope->currentText(), QString("仅连接默认数据库"));
        const auto *target = mcpTabs->currentWidget()->findChild<QLabel *>("mcpAuthorizationTarget");
        QVERIFY(target && target->text().endsWith(first.name + " / " + targetDatabase));
        QTRY_VERIFY(dialog->focusWidget() && dialog->focusWidget()->objectName() == "mcpConnectionPermission");
        auto *permission = qobject_cast<QComboBox *>(dialog->focusWidget());
        QVERIFY(permission && permission->accessibleName().startsWith(first.name));
        QVERIFY(permission->parentWidget()->property("authorizationTarget").toBool());
        permission->setCurrentIndex(permission->findData(int(AgentPermission::DataWrite)));
        reachedConnection = true;
        dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save)->click();
    });
    status->linkActivated("data-write");
    QVERIFY(reachedConnection);
    QCOMPARE(agentPermission(loadAgentPolicy(workspace), first), AgentPermission::DataWrite);
    QCOMPARE(agentPermission(loadAgentPolicy(workspace), second), AgentPermission::ReadOnly);

    pane->profileId = first.id;
    pane->database = targetDatabase;
    send->click();
    QCOMPARE(status->textFormat(), Qt::RichText); QVERIFY(status->text().contains(targetDatabase) && status->text().contains("<a href=\"connection-authorization\">") && !status->text().startsWith("直接执行需要"));
    bool reachedScope = false;
    QTimer::singleShot(0, &window, [&] {
        auto *dialog = window.findChild<QDialog *>("applicationSettings");
        QVERIFY(dialog);
        const auto reject = qScopeGuard([&] { dialog->reject(); });
        const auto focusedScope = [dialog] {
            auto *button = qobject_cast<QPushButton *>(dialog->focusWidget());
            return button && button->text() == "数据库范围" ? button : nullptr;
        };
        QTRY_VERIFY(focusedScope());
        QTimer::singleShot(0, &window, [&] {
            auto *editor = dialog->findChild<QDialog *>("mcpDatabaseScopes");
            QVERIFY(editor);
            const auto closeEditor = qScopeGuard([&] { editor->reject(); });
            QCOMPARE(editor->findChild<QLineEdit *>()->text(), targetDatabase);
            reachedScope = true;
        });
        focusedScope()->click();
    });
    status->linkActivated("connection-authorization");
    QVERIFY(reachedScope);
    QVERIFY(agentDatabaseScopes(loadAgentPolicy(workspace), first).isEmpty());

    question->setPlainText(QString(10001, QLatin1Char('x')));
    send->click();
    QCOMPARE(status->textFormat(), Qt::PlainText);
    QVERIFY(!status->text().contains("<a"));
}

void UiTest::settingsReusePagesAndRefreshChangedAuthorization() {
    using namespace quesail;
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto workspace = localStorePath(directory.path());
    QVector<ConnectionProfile> profiles;
    for (int i = 0; i < 58; ++i) {
        ConnectionProfile profile;
        profile.id = QString::number(i);
        profile.name = QString("测试连接 %1").arg(i);
        profile.driver = DatabaseKind::PostgreSQL;
        profile.host = "127.0.0.1";
        profile.database = "postgres";
        profiles.append(profile);
    }
    ProfileStore(workspace).save(profiles);
    QJsonObject policy;
    setAgentPermission(policy, profiles.back(), AgentPermission::ReadOnly);
    saveAgentPolicy(workspace, policy);
    QWidget parent;
    ApplicationSettingsEditor editor(&parent, workspace, {});
    QPointer<QDialog> window;
    QPointer<QComboBox> lastPermission;
    const auto open = [&](int category, const QString &connection, const QString &database,
                          const std::function<void(QDialog *)> &check) {
        QElapsedTimer elapsed;
        QTimer::singleShot(0, &parent, [&] {
            auto *dialog = parent.findChild<QDialog *>("applicationSettings");
            QVERIFY(dialog && dialog->isVisible());
            const auto reject = qScopeGuard([&] { dialog->reject(); });
            if (window) QCOMPARE(dialog, window.data());
            else window = dialog;
            qInfo("Preferences page %d opened in %.2f ms", category, elapsed.nsecsElapsed() / 1000000.0);
            check(dialog);
        });
        elapsed.start();
        QVERIFY(!editor.open(sql::compiler::Dialect::PostgreSQL, {}, category, profiles, connection, database));
        QVERIFY(window && window->isHidden());
    };
    const auto editorPage = [&](bool edited) {
        open(1, {}, {}, [&](QDialog *dialog) {
            QVERIFY(!dialog->findChild<QWidget *>("mcpPreferences"));
            QVERIFY(!dialog->findChild<QWidget *>("aiModelPreferences"));
            auto *font = dialog->findChild<QSpinBox *>("settingsEditorFontSize");
            QVERIFY(font);
            QCOMPARE(font->value(), ApplicationSettings{}.editorFontSize);
            if (edited) font->setValue(18);
        });
    };
    editorPage(true);
    editorPage(false);

    const auto capturePermission = [&](QDialog *dialog, const QString &name) -> QComboBox * {
        for (auto *permission : dialog->findChildren<QComboBox *>("mcpConnectionPermission"))
            if (permission->accessibleName() == name + " · MCP 权限")
                return permission;
        return nullptr;
    };
    open(mcpSettingsCategory, profiles.back().id, "warehouse", [&](QDialog *dialog) {
        lastPermission = capturePermission(dialog, profiles.back().name);
        QVERIFY(lastPermission);
        QCOMPARE(lastPermission->currentData().toInt(), int(AgentPermission::ReadOnly));
    });
    open(mcpSettingsCategory, profiles.front().id, "reporting", [&](QDialog *dialog) {
        QCOMPARE(capturePermission(dialog, profiles.back().name), lastPermission.data());
        auto *permission = capturePermission(dialog, profiles.front().name);
        QVERIFY(permission && permission->parentWidget()->property("authorizationTarget").toBool());
        QVERIFY(!lastPermission->parentWidget()->property("authorizationTarget").toBool());
        QCOMPARE(dialog->findChild<QLabel *>("mcpAuthorizationTarget")->text(),
                 QString("本次请求的目标：%1 / reporting").arg(profiles.front().name));
        permission->setCurrentIndex(permission->findData(int(AgentPermission::FullAccess)));
    });
    open(mcpSettingsCategory, profiles.front().id, "reporting", [&](QDialog *dialog) {
        auto *permission = capturePermission(dialog, profiles.front().name);
        QVERIFY(permission);
        QCOMPARE(permission->currentData().toInt(), int(AgentPermission::Inherit));
    });
    setAgentPermission(policy, profiles.front(), AgentPermission::DataWrite);
    saveAgentPolicy(workspace, policy);
    open(mcpSettingsCategory, profiles.front().id, "reporting", [&](QDialog *dialog) {
        auto *permission = capturePermission(dialog, profiles.front().name);
        QVERIFY(permission);
        QCOMPARE(permission->currentData().toInt(), int(AgentPermission::DataWrite));
    });
}

void UiTest::aiProfileListCreatesAnOllamaPreset() {
    using namespace quesail;
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto workspace = localStorePath(dir.path());
    saveAiProfiles(workspace, {});
    QTcpServer discovery;
    QVERIFY(discovery.listen(QHostAddress::LocalHost));
    QByteArray discoveryRequest;
    connect(&discovery, &QTcpServer::newConnection, this, [&] {
        auto *socket = discovery.nextPendingConnection();
        connect(socket, &QTcpSocket::readyRead, socket, [&, socket] {
            discoveryRequest += socket->readAll();
            if (!discoveryRequest.contains("\r\n\r\n")) return;
            const QByteArray body = R"({"data":[{"id":"fixture-local","context_window":65536}]})";
            socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " +
                QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
            socket->disconnectFromHost();
        });
    });
    const auto loopback = QString("http://127.0.0.1:%1/v1/chat/completions").arg(discovery.serverPort());
    MainWindow window(dir.path(), nullptr, nullptr, false);
    window.show();
    QTimer::singleShot(0, &window, [&] {
        auto *dialog = window.findChild<QDialog *>("applicationSettings");
        QVERIFY(dialog);
        const auto reject = qScopeGuard([&] { if (dialog->isVisible()) dialog->reject(); });
        dialog->findChild<QListWidget *>("settingsCategories")->setCurrentRow(aiSettingsCategory);
        auto *list = dialog->findChild<QTreeWidget *>("aiProfileList");
        QVERIFY(!list->isVisible());
        dialog->findChild<QPushButton *>("aiAddProfile")->click();
        auto *preset = dialog->findChild<QComboBox *>("aiProviderPreset");
        QVERIFY(preset && preset->isVisible());
        const auto choose = [preset](const QString &provider) {
            const auto index = preset->findText(provider);
            if (index < 0)
                return false;
            preset->setCurrentIndex(index);
            return QMetaObject::invokeMethod(preset, "activated", Qt::DirectConnection, Q_ARG(int, index));
        };
        auto *endpoint = dialog->findChild<QLineEdit *>("aiEndpoint");
        QVERIFY(choose("Gemini"));
        QCOMPARE(endpoint->text(), QString("https://generativelanguage.googleapis.com/v1beta/openai/chat/completions"));
        dialog->findChild<QLineEdit *>("aiApiKey")->setText("fixture-secret");
        QVERIFY(choose("Claude Code"));
        QVERIFY(!endpoint->isVisible());
        QVERIFY(choose("自定义接口"));
        QVERIFY(endpoint->isVisible());
        QVERIFY(dialog->findChild<QComboBox *>("aiAuthentication")->currentData().toBool());
        QVERIFY(dialog->findChild<QLineEdit *>("aiApiKey")->text().isEmpty());
        QVERIFY(choose("Ollama（本机）"));
        QVERIFY(!preset->itemIcon(preset->currentIndex()).isNull());
        QCOMPARE(endpoint->text(), QString("http://127.0.0.1:11434/v1/chat/completions"));
        endpoint->setText(loopback);
        auto *editor = dialog->findChild<QDialog *>("aiProfileEditor");
        auto *headers = editor->findChild<QPlainTextEdit *>();
        QVERIFY(headers);
        headers->setPlainText("X-Scope-Fixture: local-only");
        auto *model = dialog->findChild<QComboBox *>("aiModel");
        QTRY_COMPARE(model->currentText(), QString("fixture-local"));
        QVERIFY(discoveryRequest.contains("GET /v1/models"));
        QVERIFY(discoveryRequest.toLower().contains("x-scope-fixture: local-only"));
        QVERIFY(!discoveryRequest.contains("fixture-secret"));
        dialog->findChild<QLineEdit *>("aiProfileName")->setText("本机 Ollama");
        if (const auto path = qEnvironmentVariable("QUESAIL_AI_PREFERENCES_CAPTURE"); !path.isEmpty()) {
            QCoreApplication::processEvents();
            QVERIFY(editor->grab().save(QDir(path).filePath("ai-profile-editor.png")));
            auto *editorTabs = editor->findChild<QTabWidget *>("aiModelEditorTabs");
            editorTabs->setCurrentIndex(1);
            QCoreApplication::processEvents();
            QVERIFY(editor->grab().save(QDir(path).filePath("ai-request-settings.png")));
            QVERIFY(headers->mapTo(editorTabs->currentWidget(), QPoint()).y() < 120);
            editorTabs->setCurrentIndex(2);
            QCoreApplication::processEvents();
            QVERIFY(editor->grab().save(QDir(path).filePath("ai-token-budget.png")));
            editorTabs->setCurrentIndex(0);
        }
        dialog->findChild<QPushButton *>("aiFinishProfile")->click();
        QVERIFY(list->isVisible());
        QCOMPARE(list->topLevelItemCount(), 1);
        QCOMPARE(list->topLevelItem(0)->text(3), QString("当前"));
        dialog->findChild<QPushButton *>("aiAddProfile")->click();
        QVERIFY(choose("OpenAI 兼容接口"));
        QVERIFY(choose("DeepSeek"));
        const auto deepSeekIcon = preset->itemIcon(preset->currentIndex()).pixmap(22, 22).toImage();
        endpoint->setText("http://127.0.0.1:1/custom/v1");
        model->setEditText("deepseek-chat");
        dialog->findChild<QLineEdit *>("aiProfileName")->setText("DeepSeek fixture");
        dialog->findChild<QPushButton *>("aiFinishProfile")->click();
        QCOMPARE(list->topLevelItemCount(), 2);
        QCOMPARE(list->topLevelItem(1)->icon(0).pixmap(22, 22).toImage(), deepSeekIcon);
        dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save)->click();
    });
    window.findChild<QAction *>("applicationSettingsAction")->trigger();
    const auto config = loadAiProfiles(workspace);
    QCOMPARE(config.entries.size(), 2);
    QCOMPARE(config.entries.front().endpoint, loopback);
    QCOMPARE(config.entries.front().contextTokens, 0);
    QCOMPARE(aiContextBudget(config.entries.front()), 65536);
    QVERIFY(!config.entries.front().sendApiKey);
    QCOMPARE(config.entries.at(1).providerPreset, QString("deepseek"));
    QCOMPARE(loadAiProfileSecrets(workspace, config.entries.front()).headers.value("X-Scope-Fixture"),
             QByteArray("local-only"));
    QCOMPARE(config.current, config.entries.front().id);
}

void UiTest::aiRedisUsesLogicalDatabasesAndNativeTasks() {
    using namespace quesail;
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    ConnectionProfile redis;
    redis.id = "redis-selection";
    redis.name = "Redis fixture";
    redis.driver = DatabaseKind::Redis;
    redis.database = "0";
    const auto make = [&](const QString &id, const QString &database, const QString &) {
        AiQueryContext context;
        context.profileId = id;
        context.profileName = redis.name;
        context.driver = redis.driver;
        context.identity = redis.id;
        context.database = database.isEmpty() ? redis.database : database;
        return context;
    };
    QHash<QString, AiProfileSecrets> secrets;
    AiAssistant assistant(directory.path(), [&](bool) { return make(redis.id, "0", {}); },
        [&] { return QVector<ConnectionProfile>{redis}; },
        [](const auto &, const auto &, auto) { return false; }, [](const auto &) { return false; },
        [](const auto &) { return std::optional<ConnectionProfile>{}; }, secrets, [] {}, [] {}, nullptr);
    assistant.setContextSources(make, [](const auto &) {
        return QVector<CatalogNode>{{"redisDatabase", "db0", "0"}, {"redisDatabase", "db12", "12"}};
    });
    assistant.show();
    auto *database = assistant.findChild<QComboBox *>("aiContextDatabase");
    QVERIFY(database && database->isEnabled());
    QCOMPARE(database->currentText(), QString("db0"));
    database->showPopup();
    auto *search = database->findChild<QLineEdit *>("contextPickerSearch");
    QVERIFY(search && search->isVisible());
    search->setText("db12");
    QTest::keyClick(search, Qt::Key_Return);
    QCOMPARE(database->currentData().toString(), QString("12"));
    QCOMPARE(database->currentText(), QString("db12"));

    auto *operation = assistant.findChild<QComboBox *>("aiMode");
    QVERIFY(operation);
    operation->setCurrentIndex(operation->findData("agent"));
    operation->showPopup();
    auto *options = operation->findChild<QListWidget *>("aiOperationOptions");
    QVERIFY(options && options->isVisible());
    QCOMPARE(options->findItems("查找键和读取值", Qt::MatchExactly).size(), 1);
    QVERIFY(options->findItems("直接执行 SQL", Qt::MatchExactly).isEmpty());
    QTest::keyClick(options, Qt::Key_Escape);
    QVERIFY(assistant.findChild<QComboBox *>("aiContextSchema")->isHidden());
    redis.redis.mode = RedisMode::Cluster;
    assistant.refreshContext();
    QVERIFY(database->isHidden());
    redis.driver = DatabaseKind::Valkey;
    redis.serverVersion = "9.0.1";
    assistant.refreshContext();
    QVERIFY(database->isVisible());
}

void UiTest::mcpServiceSurvivesClosingPreferences() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    quesail::LocalStore store(quesail::localStorePath(dir.path()));
    AgentMcpRuntime runtime(dir.path());
    runtime.toggleHttp(0);
    QTRY_VERIFY_WITH_TIMEOUT(runtime.port() > 0, 5000);
    const int port = runtime.port();
    {
        std::function<bool()> save;
        std::unique_ptr<QWidget> page(createAgentMcpSettings(runtime, {}, save));
        page->findChild<QComboBox *>("mcpTransport")->setCurrentIndex(1);
        const auto preview = page->findChild<QPlainTextEdit *>("mcpConfigPreview")->toPlainText();
        QVERIFY(preview.contains(QString::number(port)));
        QVERIFY(!preview.contains(QString::fromLatin1(quesail::agentHttpToken(quesail::localStorePath(dir.path())))));
    }
    QCOMPARE(runtime.port(), port);
    runtime.toggleHttp(port);
    QTRY_VERIFY(!runtime.active());
}

void UiTest::packageEditorsKeepSeparateIdentityAndRestorableDrafts() {
    using namespace quesail;
    for(auto kind:{DatabaseKind::Oracle,DatabaseKind::Dameng,DatabaseKind::MariaDB,DatabaseKind::Firebird,DatabaseKind::OpenGauss,DatabaseKind::Kingbase}) {
        ConnectionProfile p;p.id="owned-package-ui";p.driver=kind;p.database="app";
        CatalogNode n;n.kind="packageBody";n.object=n.name="API";n.schema="APP";n.database="app";
        SourcePane draft(p,n,false);draft.resize(1100,700);draft.show();
        QCOMPARE(draft.name->text(),QString("API"));QVERIFY(draft.name->isReadOnly());
        QVERIFY(draft.editor->toPlainText().contains("PACKAGE BODY"));QVERIFY(draft.save->isEnabled());
        QVERIFY(draft.run->isHidden());QVERIFY(draft.debug->isHidden());
        QVERIFY(draft.findChild<QTabWidget*>("sourceSections")->count()==2);
        const auto source=draft.editor->toPlainText()+"\n-- owned body draft";
        draft.editor->setPlainText(source);
        SourcePane restored(p,n,false);restored.restoreState(draft.sessionState());
        QCOMPARE(restored.desiredNode().kind,QString("packageBody"));QCOMPARE(restored.desiredNode().object,QString("API"));
        QCOMPARE(restored.editor->toPlainText(),source);QVERIFY(restored.name->isReadOnly());QVERIFY(restored.dirty());
        SourceDefinition d;d.node=n;d.exists=true;d.sql=source;
        draft.acceptDefinition(d);QVERIFY(!draft.dirty());QVERIFY(!draft.save->isEnabled());
        draft.editor->appendPlainText("-- changed body");QVERIFY(draft.save->isEnabled());
        p.readOnly=true;SourcePane readonly(p,n,true);readonly.acceptDefinition(d);readonly.editor->appendPlainText("-- local notes");QVERIFY(!readonly.save->isEnabled());
    }
}

void UiTest::quotedPackageNamesKeepBoundarySpacesAcrossDrafts() {
    using namespace quesail;
    ConnectionProfile p;p.id="owned-quoted-package-ui";p.driver=DatabaseKind::Oracle;p.database="app";
    for(const auto& kind:{QString("packageSpec"),QString("packageBody")}) {
        CatalogNode n;n.kind=kind;n.object=n.name=" 包名 ";n.schema="APP";n.database="app";
        SourceDefinition d;d.node=n;d.exists=true;d.sql=packageTemplate(p,n);
        SourcePane pane(p,n,true);pane.acceptDefinition(d);
        QCOMPARE(pane.desiredNode().object,n.object);
        pane.editor->appendPlainText("-- owned local change");
        SourcePane restored(p,n,true);restored.restoreState(pane.sessionState());
        QCOMPARE(restored.desiredNode().object,n.object);
        QCOMPARE(restored.editor->toPlainText(),pane.editor->toPlainText());
        QVERIFY(!preparePackageSql(restored.editor->toPlainText(),p,restored.desiredNode(),true).isEmpty());
        if(kind=="packageBody") {
            pane.recoverPackageDraft(d,true);
            QCOMPARE(pane.desiredNode().object,n.object);
            QVERIFY(!preparePackageSql(pane.editor->toPlainText(),p,pane.desiredNode(),false).isEmpty());
            restored.restoreState(pane.sessionState());
            QCOMPARE(restored.desiredNode().object,n.object);
            QVERIFY(restored.name->isReadOnly());
        }
    }
}

void UiTest::packageObjectListsExposeCreationAndDefinitions() {
    using namespace quesail;
    for(auto kind:{DatabaseKind::Oracle,DatabaseKind::Dameng,DatabaseKind::Firebird,DatabaseKind::OpenGauss}) {
        ConnectionProfile p;p.id="owned-package-list";p.driver=kind;
        CatalogNode f;f.kind="packages";f.schema="APP";f.name="包";
        CatalogNode n=f;n.kind="package";n.name=n.object="API";
        ObjectsPane pane;pane.setContext(p,f);pane.setNodes({n},true);pane.show();
        auto* create=pane.findChild<QToolButton*>("newBrowserObject");QVERIFY(create);QVERIFY(create->isEnabled());QCOMPARE(create->text(),QString("新建包"));
        auto* grid=pane.findChild<QTableView*>();QVERIFY(grid);grid->selectRow(0);
        auto* remove=pane.findChild<QToolButton*>("deleteBrowserObject");QVERIFY(remove);QVERIFY(remove->isEnabled());
        QVERIFY(!pane.definitionOnly());p.readOnly=true;pane.setContext(p,f);QVERIFY(!create->isEnabled());QVERIFY(!remove->isEnabled());
    }
}

void UiTest::wrappedPackageDraftsDisableSqlTransformations() {
    using namespace quesail;
    QTemporaryDir own;QVERIFY(own.isValid());
    ConnectionProfile p;p.id="owned-wrapped-ui";p.driver=DatabaseKind::Oracle;
    p.name="Owned wrapped source";ProfileStore(localStorePath(own.path())).save({p});
    for(const auto* kind:{"packageSpec","packageBody"}) {
        CatalogNode n;n.kind=kind;n.name=n.object="OWNED_API";n.schema="OWNED";
        SourceDefinition d;d.node=n;d.exists=true;
        d.sql="CREATE OR REPLACE PACKAGE "+QString(n.kind=="packageBody"?"BODY ":"")+"OWNED.OWNED_API wrapped\na000000\n369\nabcd\nb\n10 10\nYWJjZA==\n";
        d.creationContext["wrapped"]=true;
        SourcePane pane(p,n,true);pane.acceptDefinition(d);
        QVERIFY(!pane.sqlToolsAvailable());
        for(const auto* control:{"formatSource","convertSource","toggleSqlOutline"}) {
            auto* button=pane.findChild<QToolButton*>(control);QVERIFY(button);QVERIFY(button->isHidden());
        }
        QVERIFY(pane.compile->isEnabled());QVERIFY(pane.properties->isEnabled());QVERIFY(pane.copy->isEnabled());
        pane.openSqlTool(EditorSqlTool::Convert);QVERIFY(pane.message->text().contains("WRAPPED"));
        QCOMPARE(pane.editor->toPlainText(),d.sql);
        pane.editor->appendPlainText("-- retained local note");
        auto state=pane.sessionState();state["outlineOpen"]=true;
        SourcePane restored(p,n,true);restored.restoreState(state);
        QVERIFY(!restored.sqlToolsAvailable());QVERIFY(!restored.sessionState()["outlineOpen"].toBool());
        QCOMPARE(restored.editor->toPlainText(),pane.editor->toPlainText());QVERIFY(restored.dirty());
        {
            QMainWindow holder;QTabWidget tabs;
            auto* saved=new SourcePane(p,n,true);saved->restoreState(state);tabs.addTab(saved,"Owned WRAPPED draft");
            WorkspaceSessionStore(own.path()).save(holder,tabs,true);
        }
        {
            MainWindow window(withSqliteFixture(own.path()));
            auto* saved=window.findChild<SourcePane*>();QVERIFY(saved);QVERIFY(!saved->sqlToolsAvailable());
            const auto original=saved->editor->toPlainText();bool found=false;
            for(auto* action:window.findChildren<QAction*>())if(action->text()=="格式化 SQL"){found=true;action->trigger();}
            QVERIFY(found);QVERIFY(!saved->editor->property("sqlFormatting").toBool());
            QTest::qWait(150);QCOMPARE(saved->editor->toPlainText(),original);
        }
        d.creationContext.remove("wrapped");d.sql=packageTemplate(p,n);
        pane.acceptDefinition(d);QVERIFY(pane.sqlToolsAvailable());
        QVERIFY(!pane.findChild<QToolButton*>("formatSource")->isHidden());
    }
}

void UiTest::packageEditorCompileAndPropertiesRespectDraftState() {
    using namespace quesail;
    for(auto driver:{DatabaseKind::Oracle,DatabaseKind::OceanBaseOracle,DatabaseKind::Dameng,
                     DatabaseKind::MariaDB,DatabaseKind::Firebird,DatabaseKind::GaussDb,
                     DatabaseKind::OpenGauss,DatabaseKind::Kingbase,DatabaseKind::HighGo,
                     DatabaseKind::Vastbase,DatabaseKind::GBase8c,DatabaseKind::OpenTenBase,DatabaseKind::Db2,DatabaseKind::PolarDbPostgres,DatabaseKind::GoldenDb,DatabaseKind::Inceptor,DatabaseKind::ArgoDb,DatabaseKind::YashanDb,DatabaseKind::SunDb,
                     DatabaseKind::GBase8s,DatabaseKind::UxDb,DatabaseKind::XuguDb,DatabaseKind::Oscar,DatabaseKind::IvorySql,DatabaseKind::MogDb}) {
        ConnectionProfile p;p.driver=driver;p.database="app";
        CatalogNode n;n.kind="packageBody";n.object=n.name="API";n.database="app";n.schema="APP";
        SourceDefinition d;d.node=n;d.exists=true;d.sql=sourceTemplate(p,n);
        SourcePane pane(p,n,true);pane.acceptDefinition(d);
        QVERIFY(pane.properties->isEnabled());QVERIFY(pane.run->isHidden());QVERIFY(pane.debug->isHidden());
        QCOMPARE(pane.compile->isHidden(),!supportsPackageCompile(driver));
        QCOMPARE(pane.compile->isEnabled(),supportsPackageCompile(driver));
        QSignalSpy properties(&pane,&SourcePane::propertiesRequested);pane.properties->click();QCOMPARE(properties.size(),1);
        if(supportsPackageCompile(driver)){QSignalSpy compile(&pane,&SourcePane::compileRequested);pane.compile->click();QCOMPARE(compile.size(),1);}
        pane.editor->appendPlainText("-- local implementation change");
        QVERIFY(!pane.compile->isEnabled());QVERIFY(pane.properties->isEnabled());
        pane.acceptDefinition(d);pane.setBusy(true);QVERIFY(!pane.compile->isEnabled());QVERIFY(!pane.properties->isEnabled());
        p.readOnly=true;SourcePane readonly(p,n,true);readonly.acceptDefinition(d);
        QVERIFY(!readonly.compile->isEnabled());QVERIFY(readonly.properties->isEnabled());
    }
}

void UiTest::packageSplitRestoresBothDraftsAndCanDetach() {
    using namespace quesail;
    QTemporaryDir workspace;
    QVERIFY(workspace.isValid());
    ConnectionProfile profile;
    profile.id = "owned-package-split";
    profile.name = "Owned package split";
    profile.driver = DatabaseKind::Oracle;
    ProfileStore(localStorePath(workspace.path())).save({profile});
    CatalogNode node;
    node.kind = "packageSpec";
    node.name = node.object = "OWNED_API";
    node.schema = "OWNED";
    QString headDraft, bodyDraft;
    {
        QMainWindow holder;
        QTabWidget tabs;
        auto *head = new SourcePane(profile, node, true);
        node.kind = "packageBody";
        auto *body = new SourcePane(profile, node, true);
        auto *split = new PackageSplitPane(head, body);
        for (auto *editor : {head, body}) {
            SourceDefinition definition;
            definition.node = editor->node;
            definition.exists = true;
            definition.sql = packageTemplate(profile, editor->node);
            editor->acceptDefinition(definition);
            editor->editor->appendPlainText("-- draft for " + editor->node.kind);
        }
        headDraft = head->editor->toPlainText();
        bodyDraft = body->editor->toPlainText();
        split->selectEditor(body);
        tabs.addTab(split, split->tabTitle());
        WorkspaceSessionStore(workspace.path()).save(holder, tabs, true);
    }
    MainWindow window(withSqliteFixture(workspace.path()));
    window.resize(1250, 800);
    window.show();
    auto *tabs = window.findChild<QTabWidget *>("queryTabs");
    QVERIFY(tabs);
    auto *split = dynamic_cast<PackageSplitPane *>(tabs->currentWidget());
    QVERIFY(split);
    QCOMPARE(split->activeEditor(), split->body);
    auto *divider = split->findChild<QSplitter *>("packageEditorSplitter");
    QVERIFY(divider);
    QCOMPARE(divider->orientation(), Qt::Horizontal);
    QCOMPARE(divider->widget(0), split->spec);
    QCOMPARE(divider->widget(1), split->body);
    QVERIFY(split->spec->editor->isVisible());
    QVERIFY(split->body->editor->isVisible());
    QVERIFY(divider->sizes().value(0) > 0);
    QVERIFY(divider->sizes().value(1) > 0);
    QCOMPARE(split->spec->editor->toPlainText(), headDraft);
    QCOMPARE(split->body->editor->toPlainText(), bodyDraft);
    QVERIFY(split->spec->save->isEnabled());
    QVERIFY(split->body->save->isEnabled());
    auto *head = split->spec;
    auto *body = split->body;
    split->detachButton->click();
    QCOMPARE(tabs->currentWidget(), body);
    QVERIFY(tabs->indexOf(head) >= 0);
    QVERIFY(tabs->indexOf(body) >= 0);
    QCOMPARE(head->editor->toPlainText(), headDraft);
    QCOMPARE(body->editor->toPlainText(), bodyDraft);
}

void UiTest::ownedPackageRecoveryUi() {
    using namespace quesail;
    const auto port=qEnvironmentVariableIntValue("QUESAIL_PACKAGE_TEST_PORT");
    const auto driver=databaseKindFromKey(qEnvironmentVariable("QUESAIL_PACKAGE_TEST_KIND"));
    if(port<=0 || port>65535 || qEnvironmentVariable("QUESAIL_PACKAGE_TEST_OWNED")!="1" ||
       (driver!=DatabaseKind::MariaDB && driver!=DatabaseKind::OpenGauss && driver!=DatabaseKind::Db2))
        QSKIP("Use scripts/test-package-objects.py mariadb opengauss db2 --ui for owned fixtures");
    ConnectionProfile p;p.id="owned-package-ui";p.name="Owned package UI";p.driver=driver;
    p.host="127.0.0.1";p.port=port;p.user=qEnvironmentVariable("QUESAIL_PACKAGE_TEST_USER");
    p.password=qEnvironmentVariable("QUESAIL_PACKAGE_TEST_PASSWORD");p.database=qEnvironmentVariable("QUESAIL_PACKAGE_TEST_DATABASE");
    p.jdbcDriverJar=qEnvironmentVariable("QUESAIL_PACKAGE_TEST_JAR");
    p.jdbcDriverClass=qEnvironmentVariable("QUESAIL_PACKAGE_TEST_CLASS");p.jdbcConnectionUrl=qEnvironmentVariable("QUESAIL_PACKAGE_TEST_URL");
    p.tls=false;p.advanced.connectTimeout=3;p.advanced.readTimeout=10;
    CatalogNode n;n.kind="packageSpec";n.object=n.name="NDG_UI_"+QUuid::createUuid().toString(QUuid::Id128).left(10);n.database=p.database;n.schema=driver==DatabaseKind::MariaDB?p.database:driver==DatabaseKind::Db2?p.user.toUpper():QString("public");
    const auto name=quoteIdentifier(n.schema,p.driver)+"."+quoteIdentifier(n.object,p.driver);
    const auto head="CREATE PACKAGE "+name+" AS FUNCTION score(p INT) RETURN INT; END;";
    const auto body="CREATE PACKAGE BODY "+name+" AS FUNCTION score(p INT) RETURN INT AS BEGIN RETURN p+1; END; END;";
    const auto created=applySourceChanges(p,{},n,head,false,cancellation());QVERIFY2(created.applied,qPrintable(created.error));
    auto b=n;b.kind="packageBody";
    const auto implemented=applySourceChanges(p,{},b,body,false,cancellation());QVERIFY2(implemented.applied,qPrintable(implemented.error));
    QTemporaryDir own;QVERIFY(own.isValid());auto stored=p;stored.password.clear();
    ProfileStore(localStorePath(own.path())).save({stored});
    int errors=0;
    QTimer modal;
    connect(&modal,&QTimer::timeout,&modal,[&]{
        if(auto* input=qobject_cast<QInputDialog*>(QApplication::activeModalWidget());input && input->textEchoMode()==QLineEdit::Password){input->setTextValue(p.password);input->accept();}
        else if(auto* error=qobject_cast<quesail::ui::MessageDialog*>(QApplication::activeModalWidget())){++errors;error->accept();}
    });modal.start(15);
    {
        MainWindow window(withSqliteFixture(own.path()));window.resize(1300,800);window.show();
        auto* tree=window.findChild<QTreeWidget*>("connectionTree");auto* nav=window.findChild<NavigationPane*>("navigationPane");
        auto* tabs=window.findChild<QTabWidget*>("queryTabs");auto* service=window.findChild<QueryService*>();QVERIFY(tree && nav && tabs && service);
        QTreeWidgetItem* root=nullptr;
        for(int i=0;i<tree->topLevelItemCount();++i)if(tree->topLevelItem(i)->data(0,Qt::UserRole).toString()==p.id)root=tree->topLevelItem(i);
        QVERIFY(root);root->setData(0,Qt::UserRole+3,true);root->setExpanded(true);
        auto add=[&](const CatalogNode& node){auto* item=new QTreeWidgetItem(root,{node.kind});item->setData(0,Qt::UserRole,p.id);item->setData(0,Qt::UserRole+2,QVariant::fromValue(node));return item;};
        auto* headerItem=add(n);auto* bodyItem=add(b);
        auto open=[&](QTreeWidgetItem* item){QMenu menu;nav->populateContextMenu(&menu,item);for(auto* action:menu.actions())if(action->text()=="设计 / 编辑定义"){QVERIFY(action->isEnabled());action->trigger();return;}QFAIL("Missing package source action");};
        {
            QMenu menu;
            nav->populateContextMenu(&menu, headerItem);
            auto *action = menu.findChild<QAction *>("contextEditPackageSplit");
            QVERIFY(action && action->isEnabled());
            action->trigger();
        }
        const auto splitTab = [&] { return dynamic_cast<PackageSplitPane *>(tabs->currentWidget()); };
        QTRY_VERIFY_WITH_TIMEOUT(splitTab() && splitTab()->spec->loaded && splitTab()->body->loaded && !service->busy(), 15000);
        auto *originalHead = splitTab()->spec;
        auto *originalBody = splitTab()->body;
        splitTab()->detachButton->click();
        open(bodyItem);
        QTRY_VERIFY_WITH_TIMEOUT(qobject_cast<SourcePane*>(tabs->currentWidget()) && qobject_cast<SourcePane*>(tabs->currentWidget())->loaded && !service->busy(),15000);
        auto* bodyPane=qobject_cast<SourcePane*>(tabs->currentWidget());QVERIFY(bodyPane);QCOMPARE(bodyPane->node.kind,QString("packageBody"));
        QCOMPARE(bodyPane, originalBody);
        bodyPane->editor->appendPlainText("-- retained UI implementation change");const auto local=bodyPane->editor->toPlainText();
        open(headerItem);
        QTRY_VERIFY_WITH_TIMEOUT(qobject_cast<SourcePane*>(tabs->currentWidget()) && qobject_cast<SourcePane*>(tabs->currentWidget())->loaded && !service->busy(),15000);
        auto* headerPane=qobject_cast<SourcePane*>(tabs->currentWidget());QVERIFY(headerPane && headerPane!=bodyPane);
        QCOMPARE(headerPane, originalHead);
        headerPane->editor->appendPlainText("-- revised UI specification");
        auto *join = headerPane->findChild<QToolButton *>("splitPackageSource");
        QVERIFY(join && join->isEnabled());
        join->click();
        QVERIFY(splitTab());
        QCOMPARE(splitTab()->spec, headerPane);
        QCOMPARE(splitTab()->body, bodyPane);
        QVERIFY(bodyPane->editor->document()->isUndoAvailable());
        QCOMPARE(bodyPane->editor->toPlainText(), local);
        open(bodyItem);
        QCOMPARE(splitTab()->activeEditor(), bodyPane);
        headerPane->save->click();
        QTRY_VERIFY_WITH_TIMEOUT(!headerPane->saving && !service->busy() && !bodyPane->baseline.exists,15000);
        QCOMPARE(errors,0);QCOMPARE(bodyPane->editor->toPlainText(),local);QVERIFY(bodyPane->save->isEnabled());QVERIFY(bodyPane->name->isReadOnly());
        QCOMPARE(window.findChildren<SourcePane*>().size(),2);
        const auto capture=qEnvironmentVariable("QUESAIL_PACKAGE_UI_SCREENSHOT");
        if(!capture.isEmpty()){QVERIFY(window.grab().save(capture));}
        const auto invalid="CREATE PACKAGE BODY "+name+" AS FUNCTION score(p INT) RETURN INT AS BEGIN RETURN +; END; END;";
        bodyPane->editor->setPlainText(invalid);bodyPane->save->click();
        QTRY_VERIFY_WITH_TIMEOUT(!bodyPane->saving && !service->busy(),15000);
        auto* failure=window.findChild<QDialog*>("databaseErrorDialog");QVERIFY(failure);QTRY_VERIFY(failure->isVisible());
        QVERIFY(bodyPane->message->text().contains(driver==DatabaseKind::Db2?"SQL":"syntax",Qt::CaseInsensitive));failure->close();
        QVERIFY(!bodyPane->needsReload);QVERIFY(!bodyPane->baseline.exists);
        bodyPane->editor->setPlainText(local);QVERIFY(bodyPane->save->isEnabled());bodyPane->save->click();
        QTRY_VERIFY_WITH_TIMEOUT(!bodyPane->saving && bodyPane->baseline.exists && !service->busy(),15000);
        QCOMPARE(errors,0);
        auto db=connectDatabase(p);const auto called=db->execute("SELECT "+name+"."+quoteIdentifier(driver==DatabaseKind::Db2?"SCORE":"score",driver)+"(7)"+(driver==DatabaseKind::Db2?" FROM dual":""),{},cancellation());
        QVERIFY2(called.error.isEmpty(),qPrintable(called.error));QCOMPARE(called.rows.value(0).value(0).toInt(),8);
        window.close();QVERIFY(!window.isVisible());
    }
    modal.stop();
    for(const auto& profile:ProfileStore(localStorePath(own.path())).load())QVERIFY(profile.password.isEmpty());
    QFile storage(localStorePath(own.path()));QVERIFY(storage.open(QIODevice::ReadOnly));QVERIFY(!storage.readAll().contains(p.password.toUtf8()));
    auto db=connectDatabase(p);const auto before=readPackageDefinition(*db,p,n,cancellation());
    const auto removed=applySourceChanges(p,before,n,{},true,cancellation());QVERIFY2(removed.applied,qPrintable(removed.error));
}

void UiTest::packageEditorOutlineNavigatesCatalogDefinitions() {
    using namespace quesail;
    for(const auto kind:{DatabaseKind::Oracle,DatabaseKind::MariaDB,DatabaseKind::Firebird,DatabaseKind::OpenGauss,DatabaseKind::YashanDb,DatabaseKind::XuguDb,DatabaseKind::GBase8s,DatabaseKind::GBase8c,DatabaseKind::OpenTenBase,DatabaseKind::Db2,DatabaseKind::PolarDbPostgres,DatabaseKind::GoldenDb,DatabaseKind::Inceptor,DatabaseKind::ArgoDb,DatabaseKind::UxDb,DatabaseKind::Oscar}){
        ConnectionProfile p;p.driver=kind;p.database="app";
        CatalogNode n;n.kind="packageBody";n.object=n.name="API";n.database="app";n.schema="APP";
        SourcePane pane(p,n,true);pane.resize(1100,700);pane.show();
        SourceDefinition d;d.node=n;d.exists=true;d.sql=sourceTemplate(p,n);
        if(kind==DatabaseKind::OpenTenBase)d.sql="CREATE NONEDITIONABLE PACKAGE BODY \"APP\".\"API\" AS $quesail$ PROCEDURE run(p INT) AS BEGIN NULL; END; $quesail$;";
        if(kind==DatabaseKind::MariaDB){d.sql.replace("CREATE PACKAGE","CREATE DEFINER=\"fixture\"@\"localhost\" PACKAGE");d.sqlMode="ORACLE";}
        pane.acceptDefinition(d);
        auto* outline=pane.findChild<QTreeWidget*>("sqlOutlineTree");QVERIFY(outline);
        QTRY_VERIFY2_WITH_TIMEOUT(outline->isEnabled() && outline->topLevelItemCount()==1,qPrintable(databaseKindKey(kind)+": "+pane.findChild<QLabel*>("sqlOutlineStatus")->text()+" / roots="+QString::number(outline->topLevelItemCount())),4500);
        QStringList labels;QTreeWidgetItemIterator it(outline);while(*it){labels<<(*it)->text(0);++it;}
        QVERIFY2(std::any_of(labels.cbegin(),labels.cend(),[](const auto& label){return label.contains("run",Qt::CaseInsensitive);}),qPrintable(databaseKindKey(kind)+": "+labels.join(" / ")));
    }
}

void UiTest::packageBodyRecoveryRetainsLocalEditsAndCreationContext() {
    using namespace quesail;
    ConnectionProfile p;p.id="owned-package-recovery";p.driver=DatabaseKind::MariaDB;p.database="app";
    CatalogNode n;n.kind="packageBody";n.object=n.name="API";n.schema="app";n.database="app";
    SourceDefinition d;d.node=n;d.exists=true;d.sql="CREATE PACKAGE BODY `app`.`API` AS PROCEDURE run AS BEGIN NULL; END; END";d.sqlMode="ORACLE";
    d.creationContext={{"charset","utf8mb4"},{"collation","utf8mb4_bin"}};
    SourcePane pane(p,n,true);pane.acceptDefinition(d);pane.editor->appendPlainText("-- retained local change");
    const auto local=pane.editor->toPlainText();
    pane.recoverPackageDraft(d,true);
    QVERIFY(pane.reload->isEnabled());
    QCOMPARE(pane.editor->toPlainText(),local);QVERIFY(!pane.baseline.exists);QVERIFY(pane.dirty());QVERIFY(pane.save->isEnabled());QVERIFY(pane.name->isReadOnly());
    QVERIFY(pane.baseline.creationContext["packageRecovery"].toBool());QCOMPARE(pane.baseline.sqlMode,QString("ORACLE"));
    SourcePane restored(p,n,false);restored.restoreState(pane.sessionState());
    QCOMPARE(restored.editor->toPlainText(),local);QVERIFY(restored.baseline.creationContext["packageRecovery"].toBool());QVERIFY(!restored.baseline.exists);
    SourcePane newlyOpened(p,n,false);newlyOpened.recoverPackageDraft(d,false);QCOMPARE(newlyOpened.editor->toPlainText(),d.sql);QVERIFY(newlyOpened.save->isEnabled());
}

void UiTest::uncertainPackageCreationCanReloadWithoutLosingRetryDraft() {
    using namespace quesail;
    ConnectionProfile p;p.id="owned-package-uncertain";p.driver=DatabaseKind::Oracle;p.database="owned";
    CatalogNode n;n.kind="packageSpec";n.object=n.name="API";n.schema="APP";n.database="owned";
    SourcePane pane(p,n,false);
    pane.name->setText("RENAMED_API");
    const auto local=pane.editor->toPlainText();
    QVERIFY(!pane.reload->isEnabled());
    pane.markPackageCreationUncertain();
    QVERIFY(pane.reload->isEnabled());QVERIFY(pane.save->isEnabled());
    QCOMPARE(pane.baseline.node.object,QString("RENAMED_API"));
    QCOMPARE(pane.editor->toPlainText(),local);QVERIFY(!pane.baseline.exists);
    SourcePane restored(p,n,false);restored.restoreState(pane.sessionState());
    QVERIFY(restored.reload->isEnabled());QVERIFY(restored.save->isEnabled());
    QCOMPARE(restored.editor->toPlainText(),local);
    SourceDefinition loaded;loaded.node=pane.baseline.node;loaded.sql=local;loaded.exists=true;
    restored.acceptDefinition(loaded);
    QVERIFY(restored.reload->isEnabled());QVERIFY(!restored.save->isEnabled());
    QVERIFY(!restored.baseline.creationContext.contains("packageCreateOutcomeUncertain"));
}

void UiTest::sqliteFunctionBrowserOffersReadOnlyProperties() {
    using namespace quesail;
    ConnectionProfile p;p.driver=DatabaseKind::SQLite;p.id="owned-function-browser";
    CatalogNode folder;folder.kind="functions";folder.database="owned.sqlite";
    CatalogNode n=folder;n.kind="builtin";n.name="abs(1)";n.object="abs";n.key="1:1:s:utf8";
    n.tableProperties["argumentCount"]=1;
    ObjectsPane pane;pane.setContext(p,folder);pane.setNodes({n},true);
    auto* list=pane.findChild<QTableView*>("objectList");
    list->setCurrentIndex(list->model()->index(0,0));
    auto* properties=pane.findChild<QToolButton*>("designBrowserObject");
    QVERIFY(properties->isEnabled());QCOMPARE(properties->text(),QString("属性"));
    QVERIFY(pane.findChild<QToolButton*>("openBrowserObject")->isEnabled());
    QVERIFY(!pane.findChild<QToolButton*>("newBrowserObject")->isEnabled());
    QVERIFY(!pane.findChild<QToolButton*>("deleteBrowserObject")->isEnabled());
    QSignalSpy action(&pane,&ObjectsPane::actionRequested);properties->click();
    QCOMPARE(action.size(),1);QCOMPARE(action[0][1].value<CatalogNode>().key,n.key);
}

void UiTest::existingRoutineEditorPreservesQuotedNameAndIdentity() {
    using namespace quesail;ConnectionProfile p;p.driver=DatabaseKind::Oracle;p.id="owned-quoted-routine";
    CatalogNode n;n.kind="function";n.object=n.name=" OWNED FUNCTION ";n.schema="OWNED";n.key="exact-overload";
    SourceDefinition d;d.node=n;d.exists=true;d.sql="CREATE FUNCTION \"OWNED\".\" OWNED FUNCTION \" RETURN INTEGER AS BEGIN RETURN 1; END;";
    SourcePane pane(p,n,true);pane.acceptDefinition(d);QCOMPARE(pane.desiredNode().object,n.object);QCOMPARE(pane.desiredNode().key,n.key);
    SourcePane restored(p,n,true);restored.restoreState(pane.sessionState());QCOMPARE(restored.desiredNode().object,n.object);QCOMPARE(restored.desiredNode().key,n.key);
}

void UiTest::packageMemberEditorRestoresOwnerAndCompilesWholeBody() {
    using namespace quesail;ConnectionProfile p;p.driver=DatabaseKind::Oracle;p.id="owned-package-editor";
    CatalogNode n;n.kind="function";n.name=n.object="OWNED_FUNCTION";n.schema="OWNED";n.key="2";n.tableProperties["packageName"]="OWNED_PACKAGE";
    SourceDefinition d;d.node=n;d.exists=true;d.sql="CREATE PACKAGE BODY OWNED.OWNED_PACKAGE AS FUNCTION OWNED_FUNCTION RETURN INTEGER IS BEGIN RETURN 1; END; END;";
    d.creationContext={{"specHash","spec"},{"bodyHash","body"}};
    SourcePane pane(p,n,true);pane.acceptDefinition(d);QVERIFY(pane.debug->isHidden());QVERIFY(pane.run->isVisibleTo(&pane));QVERIFY(pane.compile->isEnabled());QVERIFY(pane.message->text().contains("完整包体"));
    const auto state=pane.sessionState();SourcePane restored(p,n,true);restored.restoreState(state);
    QCOMPARE(restored.desiredNode().tableProperties.value("packageName").toString(),QString("OWNED_PACKAGE"));
    QCOMPARE(catalogObjectChangeSql(p,restored.desiredNode(),CatalogObjectChange::Compile),QString("ALTER PACKAGE \"OWNED\".\"OWNED_PACKAGE\" COMPILE BODY REUSE SETTINGS"));
    QCOMPARE(restored.baseline.creationContext,d.creationContext);
}

void UiTest::routineEditorPropertiesAndCompileRespectDraftAndConnectionState() {
    using namespace quesail;
    for(auto k:{DatabaseKind::Oracle,DatabaseKind::OceanBaseOracle,DatabaseKind::Dameng,
                DatabaseKind::PostgreSQL,DatabaseKind::TimescaleDb,DatabaseKind::H2,DatabaseKind::Firebird}) {
        ConnectionProfile p;p.driver=k;p.id="owned-routine-controls";
        CatalogNode n;n.kind="function";n.schema="OWNED";n.name=n.object="OWNED_FUNCTION";
        SourceDefinition d;d.node=n;d.exists=true;d.sql=sourceTemplate(p,n);
        SourcePane pane(p,n,true);pane.acceptDefinition(d);
        QCOMPARE(pane.baseline.creationContext,d.creationContext);
        QVERIFY(pane.properties->isEnabled());
        QCOMPARE(pane.compile->isHidden(),!supportsObjectCompile(k,"function"));
        QCOMPARE(pane.compile->isEnabled(),supportsObjectCompile(k,"function"));
        QSignalSpy properties(&pane,&SourcePane::propertiesRequested);
        pane.properties->click();QCOMPARE(properties.size(),1);
        pane.editor->insertPlainText("\n-- unsaved");
        QVERIFY(pane.dirty());QVERIFY(!pane.compile->isEnabled());QVERIFY(pane.properties->isEnabled());
        pane.acceptDefinition(d);pane.setBusy(true);
        QVERIFY(!pane.properties->isEnabled());QVERIFY(!pane.compile->isEnabled());
        pane.setBusy(false);
        QCOMPARE(pane.baseline.creationContext,d.creationContext);
        if(supportsObjectCompile(k,"function")) {
            QSignalSpy compile(&pane,&SourcePane::compileRequested);
            pane.compile->click();QCOMPARE(compile.size(),1);
        }
        p.readOnly=true;SourcePane readonly(p,n,true);readonly.acceptDefinition(d);
        QVERIFY(!readonly.compile->isEnabled());QVERIFY(readonly.properties->isEnabled());
    }
}

void UiTest::routineDraftRestoresParametersAndVendorIdentity() {
    using namespace quesail;
    ConnectionProfile p;p.driver=DatabaseKind::BigQuery;p.id="owned-routine-draft";p.database="project";
    CatalogNode n;n.kind="function";n.object=n.name="owned_table_function";n.database="project";n.schema="dataset";
    n.tableProperties["routineType"]="TABLE FUNCTION";
    SourceDefinition d;d.node=n;d.exists=true;d.sql="CREATE TABLE FUNCTION `project.dataset.owned_table_function`(p INT64) AS (SELECT p)";
    auto arg=n;arg.kind="parameter";arg.name="p";arg.detail="IN INT64";d.parameters<<arg;
    SourcePane pane(p,n,true);pane.acceptDefinition(d);const auto state=pane.sessionState();
    SourcePane restored(p,n,true);restored.restoreState(state);
    QCOMPARE(restored.baseline.node.tableProperties,n.tableProperties);QCOMPARE(restored.baseline.parameters.size(),1);
    QCOMPARE(restored.parameters->rowCount(),1);QVERIFY(restored.run->isEnabled());
    QCOMPARE(sourceDropSql(p,restored.baseline.node),QString("DROP TABLE FUNCTION `project.dataset.owned_table_function`"));
    QVERIFY(sourceCallSql(p,restored.baseline).contains("NULL"));
    auto oldState=state;oldState.remove("parameters");restored.restoreState(oldState);
    QVERIFY(!restored.run->isEnabled());QVERIFY(!restored.debug->isEnabled());
    QCOMPARE(restored.editor->toPlainText(),d.sql);
}

void UiTest::irisMemberEditorRestoresBodyDraftAndHidesSqlOnlyTools() {
    using namespace quesail;
    ConnectionProfile p;p.driver=DatabaseKind::Iris;p.id="owned-iris-source";p.database="USER";
    CatalogNode n;n.kind="function";n.schema="SQLUser";n.database="USER";n.name=n.object="OwnedFunction";n.key="User.funcOwnedFunction||OwnedFunction";
    SourceDefinition d;d.node=n;d.exists=true;d.sql="\tQUIT pvalue\n";
    d.creationContext={{"sourceFormat","iris-body"},{"language","objectscript"},{"className","User.funcOwnedFunction"},{"memberName","OwnedFunction"}};
    auto arg=n;arg.kind="parameter";arg.name="pvalue";arg.detail="IN INTEGER";d.parameters<<arg;
    SourcePane pane(p,n,true);pane.acceptDefinition(d);QVERIFY(!pane.dirty());
    QVERIFY(pane.compile->isEnabled());
    QCOMPARE(!pane.debug->isHidden(),debugCapabilities(p.driver).backend==DebugBackend::InterSystems);
    QVERIFY(pane.findChild<QToolButton*>("formatSource")->isHidden());QVERIFY(pane.findChild<QToolButton*>("convertSource")->isHidden());
    pane.editor->setPlainText("\tQUIT pvalue+7\n");QVERIFY(pane.dirty());QVERIFY(!pane.compile->isEnabled());
    SourcePane restored(p,n,true);restored.restoreState(pane.sessionState());
    QCOMPARE(restored.editor->toPlainText(),QString("\tQUIT pvalue+7\n"));QVERIFY(restored.dirty());
    QCOMPARE(restored.baseline.creationContext,d.creationContext);QVERIFY(restored.findChild<QToolButton*>("formatSource")->isHidden());
    d.creationContext["readOnlyDefinition"]=true;pane.acceptDefinition(d);
    QVERIFY(pane.editor->isReadOnly());QVERIFY(!pane.compile->isEnabled());QVERIFY(pane.properties->isEnabled());
    d.creationContext.remove("readOnlyDefinition");d.creationContext["sourceFormat"]="iris-query";d.creationContext["language"]="SQL";d.sql="SELECT :pvalue";
    pane.acceptDefinition(d);QVERIFY(!pane.findChild<QToolButton*>("formatSource")->isHidden());QVERIFY(pane.compile->isEnabled());
    QVERIFY(pane.debug->isHidden());
}

void UiTest::sequenceParameterFormPreviewsExactSqlAndWaitsForExecution() {
    using namespace quesail;
    ConnectionProfile p;p.driver=DatabaseKind::PostgreSQL;p.database="owned";p.name="Owned PostgreSQL";
    CatalogNode n;n.kind="sequence";n.database="owned";n.schema="public";n.object=n.name="owned_sequence";
    SequencePane pane(p,n,false);pane.show();
    QVERIFY(!pane.hasDraftChanges());
    auto* start=pane.findChild<QLineEdit*>("sequenceParameter_start");QVERIFY(start);
    auto* max=pane.findChild<QLineEdit*>("sequenceParameter_max");QVERIFY(max);
    auto* execute=pane.findChild<QPushButton*>("executeSequenceParameters");QVERIFY(execute);
    auto* preview=pane.findChild<SqlReadOnlyView*>("sequenceParameterSql");QVERIFY(preview);QVERIFY(preview->isReadOnly());
    QSignalSpy requested(&pane,&SequencePane::executeRequested),cancelled(&pane,&SequencePane::cancelRequested);
    start->setText("9007199254740993");max->setText("999999999999999999");
    QVERIFY(pane.hasDraftChanges());
    QVERIFY(execute->isEnabled());QCOMPARE(requested.count(),0);
    QVERIFY(preview->toPlainText().contains("START WITH 9007199254740993"));
    QCOMPARE(preview->toPlainText(),pane.previewSql());
    const auto sql=pane.previewSql();
    pane.findChild<QPushButton*>("sequenceParameterCopy")->click();QCOMPARE(QApplication::clipboard()->text(),sql);
    connect(&pane,&SequencePane::executeRequested,&pane,[&]{pane.setOperationBusy(true);});
    execute->click();QCOMPARE(requested.count(),1);QVERIFY(!execute->isEnabled());QVERIFY(!start->isEnabled());
    QVERIFY(pane.isOperationInProgress());
    pane.cancelOrClose();QCOMPARE(cancelled.count(),1);QVERIFY(pane.isVisible());
    SourceDesignResult stopped;stopped.cancelled=true;stopped.partial=true;pane.showResult(stopped);
    QVERIFY(!execute->isEnabled());QCOMPARE(pane.previewSql(),sql);QVERIFY(pane.findChild<QPushButton*>("sequenceParameterReload")->isEnabled());
    const auto savedState = pane.sessionState();
    SequencePane restored(p, n, false);
    restored.restoreState(savedState);
    QCOMPARE(restored.findChild<QLineEdit*>("sequenceParameter_start")->text(), QString("9007199254740993"));
    QCOMPARE(restored.previewSql(), sql);
}

void UiTest::sequenceParameterFormEditsOnlyChangedValuesAndHonorsReadonly() {
    using namespace quesail;
    ConnectionProfile p;p.driver=DatabaseKind::Oracle;p.name="Owned Oracle";
    CatalogNode n;n.kind="sequence";n.schema="APP";n.object=n.name="OWNED_SEQUENCE";
    SourceDefinition d;d.exists=true;d.node=n;d.sql="CREATE SEQUENCE APP.OWNED_SEQUENCE START WITH 1;";
    d.creationContext={{"parameters",QJsonObject{{"increment","1"},{"min","1"},{"max","9999999999999999999999999999"},{"cache","20"},{"cycle","false"},{"order","false"}}},{"alterSupported",true}};
    SequencePane pane(p,n,true);pane.acceptDefinition(d);pane.show();
    QVERIFY(!pane.hasDraftChanges());
    auto* execute=pane.findChild<QPushButton*>("executeSequenceParameters");QVERIFY(!execute->isEnabled());
    QVERIFY(!pane.findChild<QLineEdit*>("sequenceParameter_start"));QVERIFY(pane.findChild<QLineEdit*>("sequenceParameterName")->isReadOnly());
    auto* inc=pane.findChild<QLineEdit*>("sequenceParameter_increment");QVERIFY(inc);inc->setText("7");
    QVERIFY(pane.hasDraftChanges());
    QVERIFY(execute->isEnabled());QVERIFY(pane.previewSql().contains("INCREMENT BY 7"));
    QVERIFY(!pane.previewSql().contains("START"));QVERIFY(!pane.previewSql().contains("MINVALUE"));QVERIFY(!pane.previewSql().contains("CACHE"));
    inc->setText("0");QVERIFY(!execute->isEnabled());QVERIFY(pane.previewSql().isEmpty());
    p.readOnly=true;SequencePane readonly(p,n,true);readonly.acceptDefinition(d);
    QCOMPARE(readonly.previewSql(),d.sql);QVERIFY(!readonly.findChild<QPushButton*>("executeSequenceParameters")->isEnabled());
    p.readOnly=false;p.driver=DatabaseKind::DuckDb;SequencePane noAlter(p,n,true);noAlter.acceptDefinition(d);
    QCOMPARE(noAlter.previewSql(),d.sql);QVERIFY(!noAlter.findChild<QPushButton*>("executeSequenceParameters")->isEnabled());
    const auto path=qEnvironmentVariable("QUESAIL_SEQUENCE_FORM_SCREENSHOT");
    if(!path.isEmpty()){inc->setText("7");QApplication::processEvents();QVERIFY(pane.grab().save(path));}
}

void UiTest::sequenceParameterFormAdaptsTypedSequenceFields() {
    using namespace quesail;
    ConnectionProfile p;p.driver=DatabaseKind::PolarDbX;p.database="owned";
    CatalogNode n;n.kind="sequence";n.database="owned";n.name=n.object="owned_sequence";
    SequencePane pane(p,n,false);pane.show();
    auto* type=pane.findChild<QComboBox*>("sequenceParameter_sequenceType");QVERIFY(type);
    type->setCurrentIndex(type->findData("GROUP"));
    QTRY_VERIFY(pane.findChild<QLineEdit*>("sequenceParameter_unit_count"));
    QVERIFY(!pane.findChild<QLineEdit*>("sequenceParameter_increment"));
    pane.findChild<QLineEdit*>("sequenceParameter_unit_count")->setText("3");
    pane.findChild<QLineEdit*>("sequenceParameter_unit_index")->setText("1");
    QVERIFY(pane.previewSql().contains("UNIT COUNT 3 INDEX 1"));
    type=pane.findChild<QComboBox*>("sequenceParameter_sequenceType");type->setCurrentIndex(type->findData("TIME"));
    QTRY_VERIFY(!pane.findChild<QLineEdit*>("sequenceParameter_unit_count"));
    QVERIFY(pane.previewSql().startsWith("CREATE TIME SEQUENCE"));
    QVERIFY(pane.findChild<QPushButton*>("executeSequenceParameters")->isEnabled());
    SourceDefinition d;d.exists=true;d.node=n;d.sql="CREATE TIME SEQUENCE owned_sequence;";
    d.creationContext={{"parameters",QJsonObject{{"sequenceType","TIME"}}},{"alterSupported",false}};
    pane.acceptDefinition(d);QCOMPARE(pane.previewSql(),d.sql);QVERIFY(!pane.findChild<QPushButton*>("executeSequenceParameters")->isEnabled());
}

void UiTest::innoDbTablespaceDialogUsesLiveStateAndRequiresConfirmation() {
    using namespace quesail;
    const auto port = qEnvironmentVariableIntValue("QUESAIL_TEST_TRANSPORT_PORT");
    const auto engine = qEnvironmentVariable("QUESAIL_TEST_TRANSPORT_KIND");
    if (qEnvironmentVariableIntValue("QUESAIL_TEST_TRANSPORT_OWNED") != 1 || !port ||
        (engine != "mysql" && engine != "mariadb")) QSKIP("需要独立的 InnoDB 表空间测试实例");
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    ConnectionProfile profile;
    profile.id = "owned-innodb-transport";
    profile.name = "InnoDB transport fixture";
    profile.driver = engine == "mysql" ? DatabaseKind::MySQL : DatabaseKind::MariaDB;
    profile.host = "127.0.0.1";
    profile.port = port;
    profile.user = "root";
    profile.database = "ndg_target";
    profile.tls = false;
    ProfileStore(localStorePath(directory.path())).save({profile});
    const auto secret = qEnvironmentVariable("QUESAIL_TEST_TRANSPORT_PASSWORD");
    MainWindow window(withSqliteFixture(directory.path()));
    window.show();
    auto* nav = window.findChild<NavigationPane*>("navigationPane");
    QVERIFY(nav);
    for (const bool discarded : {true, false}) {
        const QString db = discarded ? "ndg_target" : "ndg_source";
        CatalogNode table;
        table.kind = "table";
        table.database = db;
        table.object = table.name = "orders";
        QTreeWidgetItem item;
        item.setData(0, Qt::UserRole, profile.id);
        item.setData(0, Qt::UserRole + 2, QVariant::fromValue(table));
        QMenu context;
        nav->populateContextMenu(&context, &item);
        auto* entry = context.findChild<QAction*>("contextInnoDbTablespaceTransport");
        QVERIFY(entry && entry->isEnabled() && !entry->icon().isNull());

        bool verified = false;
        QTimer timer;
        timer.setInterval(20);
        connect(&timer, &QTimer::timeout, &window, [&] {
            if (auto* prompt = qobject_cast<QInputDialog*>(QApplication::activeModalWidget())) {
                prompt->setTextValue(secret);
                prompt->accept();
                return;
            }
            auto* dialog = window.findChild<QDialog*>("innoDbTablespaceTransportDialog");
            if (!dialog) return;
            timer.stop();
            const auto close = qScopeGuard([&] { dialog->reject(); });
            auto* apply = dialog->findChild<QPushButton*>("executeInnoDbTablespaceTransport");
            auto* stage = dialog->findChild<QCheckBox*>("confirmInnoDbTablespaceStaging");
            auto* confirm = dialog->findChild<QLineEdit*>("confirmInnoDbTablespaceDiscard");
            auto* preview = dialog->findChild<QPlainTextEdit*>("innoDbTablespaceTransportSql");
            QVERIFY(apply && confirm && stage && preview);
            QTRY_VERIFY_WITH_TIMEOUT(!preview->toPlainText().isEmpty(), 5000);
            QVERIFY(!apply->isEnabled());
            const QString name = "`" + db + "`.`orders`";
            QCOMPARE(preview->toPlainText(),
                "ALTER TABLE " + name + (discarded ? " IMPORT TABLESPACE;" : " DISCARD TABLESPACE;"));
            if (discarded) {
                QVERIFY(stage->isVisible() && !confirm->isVisible());
                stage->setChecked(true);
            } else {
                QVERIFY(confirm->isVisible() && !stage->isVisible());
                confirm->setText("orders");
                QVERIFY(!apply->isEnabled());
                confirm->setText(name);
            }
            QVERIFY(apply->isEnabled());
            verified = true;
        });
        QTimer failsafe;
        failsafe.setSingleShot(true);
        connect(&failsafe, &QTimer::timeout, &window, [] {
            if (auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget())) dialog->reject();
        });
        timer.start();
        failsafe.start(8000);
        entry->trigger();
        QVERIFY(verified);
    }
}

void UiTest::clickHouseDatabaseExportOffersStructureOnlyForUserDatabases() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    quesail::ConnectionProfile profile;
    profile.id = "clickhouse-export-menu";
    profile.name = "ClickHouse export fixture";
    profile.driver = quesail::DatabaseKind::ClickHouse;
    profile.credentialSource = quesail::CredentialSource::Passwordless;
    profile.readOnly = true;
    quesail::ProfileStore(quesail::localStorePath(directory.path())).save({profile});
    MainWindow window(withSqliteFixture(directory.path()));
    auto* nav = window.findChild<NavigationPane*>("navigationPane");
    QVERIFY(nav);
    for (const QString& database : {QString("quesail_owned"), QString("system")}) {
        quesail::CatalogNode node;
        node.kind = "database";
        node.database = node.name = database;
        QTreeWidgetItem item;
        item.setData(0, Qt::UserRole, profile.id);
        item.setData(0, Qt::UserRole + 2, QVariant::fromValue(node));
        QMenu menu;
        nav->populateContextMenu(&menu, &item);
        auto* exportMenu = menu.findChild<QMenu*>("contextDumpDatabaseSql");
        if (database == "system") {
            QVERIFY(!exportMenu);
            continue;
        }
        QVERIFY(exportMenu);
        QAction* schemaOnly = nullptr; QAction* withData = nullptr; QAction* configured = nullptr;
        for (QAction* act : exportMenu->actions()) { if (act->objectName() == QLatin1String("dumpDatabaseSchemaOnly")) schemaOnly = act; else if (act->objectName() == QLatin1String("dumpDatabaseWithData")) withData = act; else if (act->objectName() == QLatin1String("dumpDatabaseConfigured")) configured = act; }
        QVERIFY(schemaOnly && schemaOnly->isEnabled() && !withData && configured && configured->isEnabled());
    }
}

void UiTest::tablespaceNavigationFormsPreviewAndConfirm() {
    using namespace quesail;
    QTemporaryDir directory;
    ConnectionProfile p;
    p.id = "owned-tablespace-ui";
    p.name = "表空间测试连接";
    p.driver = DatabaseKind::PostgreSQL;
    p.host = "127.0.0.1";
    p.port = 1;
    p.database = "owned";
    p.user = "owned";
    p.tls = false;
    p.credentialSource = CredentialSource::Passwordless;
    ProfileStore(localStorePath(directory.path())).save({p});
    MainWindow window(withSqliteFixture(directory.path()));
    window.show();
    auto* nav = window.findChild<NavigationPane*>("navigationPane");
    QVERIFY(nav);
    const auto setNode = [&](QTreeWidgetItem& item, const CatalogNode& node) {
        item.setData(0, Qt::UserRole, p.id);
        item.setData(0, Qt::UserRole+2, QVariant::fromValue(node));
    };
    CatalogNode folder;
    folder.kind = "tablespaces";
    folder.name = "表空间";
    QTreeWidgetItem item;
    setNode(item, folder);
    QMenu createMenu;
    nav->populateContextMenu(&createMenu, &item);
    auto* create = createMenu.actions().value(0);
    QVERIFY(create);
    QCOMPARE(create->text(), QString("新建表空间"));

    create->trigger();
    QVERIFY(!window.findChild<QDialog*>("tablespaceDialog"));
    auto* pane = window.findChild<QWidget*>("tablespacePane");
    QVERIFY(pane && pane->findChild<QPushButton*>("tablespacePaneNewBtn"));
    QTRY_VERIFY_WITH_TIMEOUT(window.findChild<QDialog*>("tablespaceActionDialog") != nullptr, 3000);
    auto* createDlg = window.findChild<QDialog*>("tablespaceActionDialog");
    auto* run = createDlg->findChild<QPushButton*>("tablespaceActionExecuteBtn");
    auto* name = createDlg->findChild<QLineEdit*>("tablespaceActionName");
    auto* path = createDlg->findChild<QLineEdit*>("tablespaceActionPath");
    auto* sql = createDlg->findChild<QPlainTextEdit*>("tablespaceSqlPreview");
    QVERIFY(run && name && path && sql && !run->isEnabled());
    name->setText("owned_space");
    QVERIFY(!run->isEnabled());
    path->setText("/server/owned_space");
    QVERIFY(run->isEnabled() && sql->toPlainText().contains("LOCATION E'/server/owned_space'"));
    createDlg->reject();
    QTRY_VERIFY_WITH_TIMEOUT(window.findChild<QDialog*>("tablespaceActionDialog") == nullptr, 3000);

    CatalogNode space;
    space.kind = "tablespace";
    space.object = space.name = "owned_space";
    space.expandable = false;
    setNode(item, space);
    QMenu manageMenu;
    nav->populateContextMenu(&manageMenu, &item);
    QAction* manageAction = nullptr;
    for (auto* menuAction : manageMenu.actions())
        if (menuAction->text() == "管理表空间") manageAction = menuAction;
    QVERIFY(manageAction && manageAction->menu() == nullptr);
    manageAction->trigger();
    QVERIFY(!window.findChild<QDialog*>("tablespaceDialog"));
    qobject_cast<TablespacePane*>(pane)->setTablespacesForTest({space});
    auto* dropBtn = pane->findChild<QPushButton*>("tablespacePaneDropBtn");
    QVERIFY(dropBtn);
    QTRY_VERIFY_WITH_TIMEOUT(dropBtn->isEnabled(), 5000);
    dropBtn->click();
    QTRY_VERIFY_WITH_TIMEOUT(window.findChild<QDialog*>("tablespaceActionDialog") != nullptr, 3000);
    auto* dropDlg = window.findChild<QDialog*>("tablespaceActionDialog");
    auto* dropRun = dropDlg->findChild<QPushButton*>("tablespaceActionExecuteBtn");
    auto* dropConfirm = dropDlg->findChild<QLineEdit*>("tablespaceActionConfirm");
    QVERIFY(dropRun && dropConfirm && !dropRun->isEnabled());
    dropConfirm->setText("OWNED_SPACE");
    QVERIFY(!dropRun->isEnabled());
    dropConfirm->setText("owned_space");
    QVERIFY(dropRun->isEnabled());
    dropDlg->reject();
    QTRY_VERIFY_WITH_TIMEOUT(window.findChild<QDialog*>("tablespaceActionDialog") == nullptr, 3000);

    space.object = "pg_default";
    setNode(item, space);
    QMenu protectedMenu;
    nav->populateContextMenu(&protectedMenu, &item);
    for (auto* action : protectedMenu.actions())
        QVERIFY(action->text() != "管理表空间");
}

void UiTest::mongoDatabaseAndCqlIndexForms() {
    using namespace quesail;
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    ConnectionProfile mongo;
    mongo.id = "owned-mongo-ui";
    mongo.name = "Owned MongoDB";
    mongo.driver = DatabaseKind::MongoDb;
    mongo.host = "127.0.0.1";
    mongo.port = 1;
    mongo.tls = false;
    mongo.credentialSource = CredentialSource::Passwordless;
    auto cql = mongo;
    cql.id = "owned-cql-ui";
    cql.name = "Owned Cassandra";
    cql.driver = DatabaseKind::Cassandra;
    ProfileStore(localStorePath(directory.path())).save({mongo, cql});
    MainWindow window(withSqliteFixture(directory.path()));
    window.show();
    auto* nav = window.findChild<NavigationPane*>("navigationPane");
    QVERIFY(nav);
    const auto setNode = [](QTreeWidgetItem& item, const ConnectionProfile& profile, const CatalogNode& node) {
        item.setData(0, Qt::UserRole, profile.id);
        item.setData(0, Qt::UserRole+2, QVariant::fromValue(node));
    };
    QTreeWidgetItem item;
    CatalogNode node;
    node.kind = "connection";
    setNode(item, mongo, node);
    QMenu createMenu;
    nav->populateContextMenu(&createMenu, &item);
    auto* create = createMenu.findChild<QAction*>("contextNewDatabase");
    QVERIFY(create && create->isEnabled());
    bool mongoPreview = false;
    QTimer::singleShot(0, &window, [&] {
        auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        QVERIFY(dialog);
        const auto close = qScopeGuard([&] { dialog->reject(); });
        QCOMPARE(dialog->objectName(), QString("namespaceDialog"));
        auto* database = dialog->findChild<QLineEdit*>("namespaceName");
        auto* collection = dialog->findChild<QLineEdit*>("mongoFirstCollection");
        auto* sql = dialog->findChild<QPlainTextEdit*>("namespaceSqlPreview");
        auto* apply = dialog->findChild<QPushButton*>("executeNamespaceCreate");
        QVERIFY(database && collection && sql && apply);
        database->setText("owned_db");
        QVERIFY(!apply->isEnabled());
        collection->setText("owned_items");
        QVERIFY(apply->isEnabled());
        QVERIFY(sql->toPlainText().contains("owned_items"));
        mongoPreview = true;
    });
    create->trigger();
    QVERIFY(mongoPreview);

    node.kind = "index";
    node.schema = "owned_keyspace";
    node.object = "items";
    node.name = node.key = "OwnedIndex";
    setNode(item, cql, node);
    QMenu dropMenu;
    nav->populateContextMenu(&dropMenu, &item);
    auto* drop = dropMenu.findChild<QAction*>("contextDropCqlIndex");
    QVERIFY(drop && drop->isEnabled());
    bool dropPreview = false;
    QTimer::singleShot(0, &window, [&] {
        auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        QVERIFY(dialog);
        const auto close = qScopeGuard([&] { dialog->reject(); });
        QCOMPARE(dialog->objectName(), QString("cqlIndexDialog"));
        auto* name = dialog->findChild<QLineEdit*>("confirmNamespaceDrop");
        auto* sql = dialog->findChild<QPlainTextEdit*>("cqlIndexPreview");
        auto* apply = dialog->findChild<QPushButton*>("executeNamespaceDrop");
        QVERIFY(name && sql && apply);
        QVERIFY(!apply->isEnabled());
        name->setText("ownedindex");
        QVERIFY(!apply->isEnabled());
        name->setText("OwnedIndex");
        QVERIFY(apply->isEnabled());
        QVERIFY(sql->toPlainText().contains("DROP INDEX \"owned_keyspace\".\"OwnedIndex\""));
        dropPreview = true;
    });
    drop->trigger();
    QVERIFY(dropPreview);

    node.kind = "indexes";
    node.schema = "owned_keyspace";
    node.object = "items";
    node.name = "索引";
    node.key.clear();
    setNode(item, cql, node);
    QMenu newIndexMenu;
    nav->populateContextMenu(&newIndexMenu, &item);
    auto* createIndex = newIndexMenu.findChild<QAction*>("contextNewCqlIndex");
    QVERIFY(createIndex && createIndex->isEnabled());
    auto* tabs = window.findChild<QTabWidget*>("queryTabs");
    QVERIFY(tabs);
    const int beforeTabs = tabs->count();
    createIndex->trigger();
    QVERIFY(!QApplication::activeModalWidget());
    QCOMPARE(tabs->count(), beforeTabs + 1);
    auto* cqlIndexPane = qobject_cast<CqlIndexPane*>(tabs->currentWidget());
    QVERIFY(cqlIndexPane);
    QVERIFY(!cqlIndexPane->hasDraftChanges());
    window.service_.cancel();
    QTRY_VERIFY(!window.service_.busy());
    cqlIndexPane->findChild<QLineEdit*>("cqlIndexName")->setText("idx_items_note");
    QVERIFY(cqlIndexPane->hasDraftChanges());
    bool promptedCqlDirtyClose = false;
    QTimer::singleShot(0, &window, [&] {
        if (auto* box = qobject_cast<quesail::ui::MessageDialog*>(QApplication::activeModalWidget())) {
            QCOMPARE(box->objectName(), QString("workspaceDiscardChanges"));
            promptedCqlDirtyClose = true;
            box->button(QMessageBox::Discard)->click();
        }
    });
    window.requestCloseWorkspaceTab(cqlIndexPane);
    QVERIFY(promptedCqlDirtyClose);
    QTRY_COMPARE(tabs->count(), beforeTabs);

    node.schema = "system_schema";
    setNode(item, cql, node);
    QMenu systemMenu;
    nav->populateContextMenu(&systemMenu, &item);
    QVERIFY(!systemMenu.findChild<QAction*>("contextDropCqlIndex"));
}

void UiTest::objectCreationOpensPaneTabsInsteadOfDialogs() {
    using namespace quesail;
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    ConnectionProfile pg;
    pg.id = "owned-pg-pane";
    pg.name = "Owned PostgreSQL";
    pg.driver = DatabaseKind::PostgreSQL;
    pg.host = "127.0.0.1";
    pg.port = 1;
    pg.database = "owned";
    pg.credentialSource = CredentialSource::Passwordless;

    auto mssql = pg;
    mssql.id = "owned-mssql-pane";
    mssql.name = "Owned SQL Server";
    mssql.driver = DatabaseKind::SQLServer;

    auto cql = pg;
    cql.id = "owned-cql-pane";
    cql.name = "Owned Cassandra";
    cql.driver = DatabaseKind::Cassandra;

    ProfileStore(localStorePath(directory.path())).save({pg, mssql, cql});
    MainWindow window(withSqliteFixture(directory.path()));
    window.show();
    auto* nav = window.findChild<NavigationPane*>("navigationPane");
    auto* tabs = window.findChild<QTabWidget*>("queryTabs");
    QVERIFY(nav && tabs);

    const auto setNode = [](QTreeWidgetItem& item, const ConnectionProfile& profile, const CatalogNode& node) {
        item.setData(0, Qt::UserRole, profile.id);
        item.setData(0, Qt::UserRole + 2, QVariant::fromValue(node));
    };

    // 1. Sequence creation opens a SequencePane tab instead of a dialog
    QTreeWidgetItem item;
    CatalogNode seqFolder;
    seqFolder.kind = "sequences";
    seqFolder.database = "owned";
    seqFolder.schema = "public";
    seqFolder.name = "序列";
    setNode(item, pg, seqFolder);
    QMenu seqMenu;
    nav->populateContextMenu(&seqMenu, &item);
    auto* newSeq = seqMenu.findChild<QAction*>("contextNewSequence");
    QVERIFY(newSeq && newSeq->isEnabled());
    newSeq->trigger();
    QVERIFY(!QApplication::activeModalWidget());
    auto* seqPane = qobject_cast<SequencePane*>(tabs->currentWidget());
    QVERIFY(seqPane);
    QVERIFY(!seqPane->hasDraftChanges());
    seqPane->findChild<QLineEdit*>("sequenceParameterName")->setText("orders_seq");
    QVERIFY(seqPane->hasDraftChanges());
    QVERIFY(tabs->tabText(tabs->indexOf(seqPane)).contains("orders_seq"));
    const auto seqState = seqPane->sessionState();
    QVERIFY(window.restoreObjectDesignWorkspace(seqState));
    auto* restoredSeq = qobject_cast<SequencePane*>(tabs->currentWidget());
    QVERIFY(restoredSeq && restoredSeq != seqPane);
    QCOMPARE(restoredSeq->findChild<QLineEdit*>("sequenceParameterName")->text(), QString("orders_seq"));
    restoredSeq->findChild<QLineEdit*>("sequenceParameterName")->setText("new_sequence");
    window.requestCloseWorkspaceTab(restoredSeq);

    // 2. SQL Server indexed view creation & unique clustered index build open SqlServerIndexedViewPane tabs
    CatalogNode viewFolder;
    viewFolder.kind = "views";
    viewFolder.database = "owned";
    viewFolder.schema = "dbo";
    viewFolder.name = "视图";
    setNode(item, mssql, viewFolder);
    QMenu viewFolderMenu;
    nav->populateContextMenu(&viewFolderMenu, &item);
    auto* newIdxView = viewFolderMenu.findChild<QAction*>("contextNewSqlServerIndexedView");
    QVERIFY(newIdxView && newIdxView->isEnabled());
    newIdxView->trigger();
    QVERIFY(!QApplication::activeModalWidget());
    auto* idxViewPane = qobject_cast<SqlServerIndexedViewPane*>(tabs->currentWidget());
    QVERIFY(idxViewPane);
    QVERIFY(!idxViewPane->hasDraftChanges());
    idxViewPane->findChild<QLineEdit*>("sqlServerIndexedViewName")->setText("v_sales_summary");
    idxViewPane->findChild<QLineEdit*>("sqlServerIndexedViewIndex")->setText("IX_v_sales_summary");
    QVERIFY(idxViewPane->hasDraftChanges());
    const auto idxViewState = idxViewPane->sessionState();
    QVERIFY(window.restoreObjectDesignWorkspace(idxViewState));
    auto* restoredIdxView = qobject_cast<SqlServerIndexedViewPane*>(tabs->currentWidget());
    QVERIFY(restoredIdxView && restoredIdxView != idxViewPane);
    QCOMPARE(restoredIdxView->findChild<QLineEdit*>("sqlServerIndexedViewName")->text(), QString("v_sales_summary"));

    CatalogNode existingView;
    existingView.kind = "view";
    existingView.database = "owned";
    existingView.schema = "dbo";
    existingView.object = existingView.name = "v_existing_sb";
    existingView.tableProperties["sqlServerSchemaBound"] = true;
    existingView.tableProperties["sqlServerIndexed"] = false;
    setNode(item, mssql, existingView);
    QMenu existingViewMenu;
    nav->populateContextMenu(&existingViewMenu, &item);
    auto* buildClustered = existingViewMenu.findChild<QAction*>("contextBuildSqlServerIndexedView");
    QVERIFY(buildClustered && buildClustered->isEnabled());
    buildClustered->trigger();
    QVERIFY(!QApplication::activeModalWidget());
    auto* buildPane = qobject_cast<SqlServerIndexedViewPane*>(tabs->currentWidget());
    QVERIFY(buildPane && buildPane != idxViewPane);
    QCOMPARE(buildPane->findChild<QLineEdit*>("sqlServerIndexedViewIndex")->text(), QString("IX_v_existing_sb"));
    window.service_.cancel();
    QTRY_VERIFY_WITH_TIMEOUT(!window.service_.busy(), 15000);

    // 3. CQL materialized view creation & editing open CqlViewPane tabs
    CatalogNode cqlViewsFolder;
    cqlViewsFolder.kind = "views";
    cqlViewsFolder.schema = "owned_keyspace";
    cqlViewsFolder.name = "物化视图";
    setNode(item, cql, cqlViewsFolder);
    QMenu cqlViewFolderMenu;
    nav->populateContextMenu(&cqlViewFolderMenu, &item);
    auto* newCqlView = cqlViewFolderMenu.findChild<QAction*>("contextNewCqlView");
    QVERIFY(newCqlView && newCqlView->isEnabled());
    newCqlView->trigger();
    QVERIFY(!QApplication::activeModalWidget());
    auto* cqlViewCreatePane = qobject_cast<CqlViewPane*>(tabs->currentWidget());
    QVERIFY(cqlViewCreatePane);
    window.service_.cancel();
    QTRY_VERIFY_WITH_TIMEOUT(!window.service_.busy(), 15000);
    cqlViewCreatePane->findChild<QLineEdit*>("cqlViewName")->setText("mv_items");
    QVERIFY(cqlViewCreatePane->hasDraftChanges());
    const auto cqlViewState = cqlViewCreatePane->sessionState();
    QVERIFY(window.restoreObjectDesignWorkspace(cqlViewState));
    auto* restoredCqlView = qobject_cast<CqlViewPane*>(tabs->currentWidget());
    QVERIFY(restoredCqlView && restoredCqlView != cqlViewCreatePane);
    QCOMPARE(restoredCqlView->findChild<QLineEdit*>("cqlViewName")->text(), QString("mv_items"));

    // Closing a dirty ObjectDesignPane prompts confirmation instead of silently dropping changes.
    bool promptedDirtyClose = false;
    QTimer::singleShot(0, &window, [&] {
        if (auto* box = qobject_cast<quesail::ui::MessageDialog*>(QApplication::activeModalWidget())) {
            QCOMPARE(box->objectName(), QString("workspaceDiscardChanges"));
            promptedDirtyClose = true;
            box->button(QMessageBox::Discard)->click();
        }
    });
    const int beforeDirtyClose = tabs->count();
    window.requestCloseWorkspaceTab(restoredCqlView);
    QVERIFY(promptedDirtyClose);
    QTRY_COMPARE(tabs->count(), beforeDirtyClose - 1);

    CatalogNode cqlExistingView;
    cqlExistingView.kind = "view";
    cqlExistingView.schema = "owned_keyspace";
    cqlExistingView.object = cqlExistingView.name = "mv_items";
    cqlExistingView.key = "mv_id";
    setNode(item, cql, cqlExistingView);
    QMenu cqlViewEditMenu;
    nav->populateContextMenu(&cqlViewEditMenu, &item);
    auto* editCqlView = cqlViewEditMenu.findChild<QAction*>("contextEditCqlView");
    QVERIFY(editCqlView && editCqlView->isEnabled());
    editCqlView->trigger();
    QVERIFY(!QApplication::activeModalWidget());
    auto* cqlViewEditPane = qobject_cast<CqlViewPane*>(tabs->currentWidget());
    QVERIFY(cqlViewEditPane && cqlViewEditPane != cqlViewCreatePane);

    window.service_.cancel();
    QTRY_VERIFY(!window.service_.busy());

    const auto shotDir = qEnvironmentVariable("QUESAIL_UI_SCREENSHOT_DIR");
    if (!shotDir.isEmpty()) {
        QDir().mkpath(shotDir);
        window.resize(1180, 740);
        const auto snap = [&](QWidget* pane, const QString& fileName) {
            tabs->setCurrentWidget(pane);
            QApplication::processEvents();
            QVERIFY(window.grab().save(shotDir + "/" + fileName));
        };
        snap(seqPane, "pane_sequence.png");
        snap(idxViewPane, "pane_sqlserver_indexed_view.png");
        snap(cqlViewCreatePane, "pane_cql_view.png");
        CatalogNode tblNode;
        tblNode.kind = "table";
        tblNode.schema = "owned_keyspace";
        tblNode.object = tblNode.name = "items";
        setNode(item, cql, tblNode);
        auto* cqlIdx = window.openCqlIndexPane(cql.id, tblNode);
        QVERIFY(cqlIdx);
        window.service_.cancel();
        QTRY_VERIFY(!window.service_.busy());
        snap(cqlIdx, "pane_cql_index.png");
    }
}

void UiTest::databaseErrorDialogDisplaysStyledHeaderAndCopiesError() {
    using namespace quesail;
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    MainWindow window(withSqliteFixture(directory.path()));
    window.show();
    const QString title = "对象加载失败";
    const QString detail = "connection to server at \"127.0.0.1\", port 5966 failed: Connection refused\n"
                           "\tIs the server running on that host and accepting TCP/IP connections?";
    window.showError(title, detail);
    auto* dialog = window.findChild<QDialog*>("databaseErrorDialog");
    QVERIFY(dialog && dialog->isVisible());
    auto* titleLabel = dialog->findChild<QLabel*>("databaseErrorTitle");
    auto* details = dialog->findChild<QPlainTextEdit*>("databaseErrorDetails");
    auto* copy = dialog->findChild<QPushButton*>("copyDatabaseError");
    auto* copied = dialog->findChild<QLabel*>("databaseErrorCopied");
    auto* ok = dialog->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok);
    QVERIFY(titleLabel && details && copy && copied && ok);
    QCOMPARE(titleLabel->text(), title);
    QCOMPARE(details->toPlainText(), detail);
    QVERIFY(ok->property("primary").toBool());
    QVERIFY(!copied->isVisible());
    const auto shotDir = qEnvironmentVariable("QUESAIL_UI_SCREENSHOT_DIR");
    if (!shotDir.isEmpty()) {
        QDir().mkpath(shotDir);
        QApplication::processEvents();
        QVERIFY(dialog->grab().save(shotDir + "/database_error_dialog.png"));
    }
    copy->click();
    QCOMPARE(QApplication::clipboard()->text(), detail);
    QVERIFY(copied->isVisible());
    ok->click();
    QVERIFY(!dialog->isVisible());
}

void UiTest::dependencyTabsAndGraphShowDirectedRelations() {
    using namespace quesail;
    ConnectionProfile profile;
    profile.driver = DatabaseKind::SQLite;
    profile.database = "/tmp/owned-dependency-ui.db";
    CatalogNode node;
    node.kind = "view";
    node.schema = "main";
    node.object = node.name = "order_view";
    ui::ObjectDetailsDialog dialog(profile, node, nullptr, "dependencies");
    QString requestId;
    bool requested = false, complete = false;
    dialog.requestDependencies = [&](bool fullGraph, const QString& request) {
        requested = true;
        complete = fullGraph;
        requestId = request;
        return true;
    };
    dialog.show();
    auto* tabs = dialog.findChild<QTabWidget*>("objectPropertiesTabs");
    QVERIFY(tabs);
    QCOMPARE(tabs->tabText(2), QString("依赖关系"));
    QCOMPARE(tabs->tabText(3), QString("被依赖关系"));
    QCOMPARE(tabs->tabText(4), QString("依赖图"));
    CatalogObjectDetails details;
    details.sql = "CREATE VIEW order_view AS SELECT * FROM orders";
    dialog.showDetails(details);
    QVERIFY(requested);
    QVERIFY(!complete);
    QVERIFY(!requestId.isEmpty());
    CatalogDependencyObject view{"view", {}, "main", "order_view", {}, {}};
    CatalogDependencyObject orders{"table", {}, "main", "orders", {}, {}};
    CatalogDependencyObject customers{"table", {}, "main", "customers", {}, {}};
    CatalogDependencyResult result;
    result.metadata = true;
    result.edges = {{view, orders}, {view, customers}, {orders, customers}};
    dialog.showDependencies(result);
    auto* dependencies = dialog.findChild<QTreeWidget*>("objectDependenciesList");
    auto* dependents = dialog.findChild<QTreeWidget*>("objectDependentsList");
    auto* graphWidget = dialog.findChild<QWidget*>("dependencyGraphView");
    auto* graph = dynamic_cast<ui::DependencyGraphView*>(graphWidget);
    QVERIFY(dependencies && dependents && graph);
    QCOMPARE(dependencies->topLevelItemCount(), 2);
    QCOMPARE(dependents->topLevelItemCount(), 0);
    QCOMPARE(graph->nodeCount(), 3);
    QCOMPARE(graph->edgeCount(), 3);
    auto* full = dialog.findChild<QToolButton*>("dependenciesFullGraph");
    QVERIFY(full);
    full->click();
    QVERIFY(complete);
    CatalogDependencyResult fullResult = result;
    dialog.showDependencies(fullResult);
    QCOMPARE(tabs->currentIndex(), 4);
    QCOMPARE(graph->nodeCount(), 3);
    QCOMPARE(graph->edgeCount(), 3);
    const auto edge = result.edges.at(0);
    QVERIFY(catalogDependencyMatches(edge.dependent, view));
    QVERIFY(!catalogDependencyMatches(edge.referenced, view));
    QVERIFY(supportsObjectDependencies(profile.driver, node.kind));
}

void UiTest::mongoObjectPropertiesKeepOrderedJson() {
    using namespace quesail;
    ConnectionProfile profile;
    profile.driver = DatabaseKind::MongoDb;
    CatalogNode node;
    node.kind = "index";
    node.name = "owned_index";
    ui::ObjectDetailsDialog dialog(profile, node, nullptr);
    dialog.show();
    auto* tabs = dialog.findChild<QTabWidget*>();
    QVERIFY(tabs);
    QCOMPARE(tabs->tabText(1), QString("目录 JSON"));
    tabs->setCurrentIndex(1);
    CatalogObjectDetails details;
    details.sql = R"({"key":{"z":1,"a":-1},"name":"owned_index"})";
    dialog.showDetails(details);
    auto* copy = dialog.findChild<QToolButton*>("copySqlPreview");
    auto* format = dialog.findChild<QToolButton*>("formatSqlPreview");
    QVERIFY(copy && copy->isEnabled());
    QVERIFY(format && !format->isVisible() && !format->isEnabled());
    QCOMPARE(copy->text(), QString("复制 JSON"));
    copy->click();
    QCOMPARE(QApplication::clipboard()->text(), details.sql);
}

void UiTest::ownedSequenceParameterMenuLifecycle() {
    using namespace quesail;
    const auto jar=qEnvironmentVariable("QUESAIL_JDBC_TEST_H2_JAR");
    if(jar.isEmpty()) QSKIP("Select an official H2 JAR for an owned temporary UI database");
    QTemporaryDir own;QVERIFY(own.isValid());
    ConnectionProfile p;p.id="owned-sequence-form-ui";p.name="Owned sequence form";p.driver=DatabaseKind::H2Legacy;
    p.user="sa";p.tls=false;p.database="owned_sequences";p.credentialSource=CredentialSource::Passwordless;
    p.jdbcDriverJar=jar;p.jdbcDriverClass="org.h2.Driver";p.jdbcConnectionUrl="jdbc:h2:"+own.filePath("database");
    CatalogNode n;n.kind="sequence";n.database=p.database;n.schema="PUBLIC";n.object=n.name="OWNED_SEQUENCE";
    auto seeded=applySequenceChanges(p,{},n,sequenceTemplate(p,n),false,cancellation());QVERIFY2(seeded.applied,qPrintable(seeded.error));
    ProfileStore(localStorePath(own.path())).save({p});
    MainWindow window(withSqliteFixture(own.path()));window.resize(1300,800);window.show();
    auto* nav=window.findChild<NavigationPane*>("navigationPane");auto* tree=window.findChild<QTreeWidget*>("connectionTree");
    auto* tabs=window.findChild<QTabWidget*>("queryTabs");QVERIFY(nav && tree && tabs);
    QTreeWidgetItem* root=nullptr;
    for(int i=0;i<tree->topLevelItemCount();++i)if(tree->topLevelItem(i)->data(0,Qt::UserRole).toString()==p.id)root=tree->topLevelItem(i);
    QVERIFY(root);root->setExpanded(true);root->setData(0,Qt::UserRole+3,true);
    auto add=[&](CatalogNode node){auto* item=new QTreeWidgetItem(root,{node.name});item->setData(0,Qt::UserRole,p.id);item->setData(0,Qt::UserRole+2,QVariant::fromValue(node));return item;};
    auto* item=add(n);
    QMenu sourceMenu;nav->populateContextMenu(&sourceMenu,item);
    QAction* edit=nullptr;
    for(auto* a:sourceMenu.actions())if(a->text()=="编辑定义")edit=a;
    QVERIFY(edit);edit->trigger();
    auto* source=qobject_cast<SourcePane*>(tabs->currentWidget());QVERIFY(source);QTRY_VERIFY_WITH_TIMEOUT(source->loaded,10000);
    const QString draft="ALTER SEQUENCE PUBLIC.OWNED_SEQUENCE INCREMENT BY 3;";
    source->editor->setPlainText(draft);QVERIFY(source->dirty());
    QMenu formMenu;nav->populateContextMenu(&formMenu,item);QAction* visual=nullptr;
    for(auto* a:formMenu.actions())if(a->objectName()=="contextEditSequence")visual=a;
    QVERIFY(visual);visual->trigger();
    QVERIFY(!QApplication::activeModalWidget());
    auto* seqPane=qobject_cast<SequencePane*>(tabs->currentWidget());QVERIFY(seqPane);
    QTRY_VERIFY_WITH_TIMEOUT(!seqPane->isOperationInProgress() && seqPane->findChild<QLineEdit*>("sequenceParameter_increment") && seqPane->findChild<QLineEdit*>("sequenceParameter_increment")->isEnabled(),10000);
    auto* inc=seqPane->findChild<QLineEdit*>("sequenceParameter_increment");QVERIFY(inc);
    inc->setText("7");
    const QString displayed=seqPane->previewSql();
    QVERIFY(displayed.contains("INCREMENT BY 7"));QVERIFY(!displayed.contains("START"));
    auto* run=seqPane->findChild<QPushButton*>("executeSequenceParameters");QVERIFY(run && run->isEnabled());
    run->click();
    QTRY_VERIFY_WITH_TIMEOUT(!seqPane->isOperationInProgress() && seqPane->changedServer(),15000);
    QCOMPARE(source->editor->toPlainText(),draft);QVERIFY(source->dirty());QVERIFY(source->needsReload);QVERIFY(!source->save->isEnabled());
    {
        auto db=connectDatabase(p);const auto after=readSequenceDefinition(*db,p,n,cancellation());
        QCOMPARE(after.creationContext["parameters"].toObject()["increment"].toString(),QString("7"));
        auto next=db->execute("SELECT NEXT VALUE FOR PUBLIC.OWNED_SEQUENCE",{},cancellation());QVERIFY(next.error.isEmpty());
        QCOMPARE(next.rows.front().front().toString(),QString("1"));
    }
}

void UiTest::sequenceEditorPreservesAlterDraftAndCreateDefinition() {
    using namespace quesail;
    ConnectionProfile profile;profile.driver=DatabaseKind::PostgreSQL;profile.id="owned-sequence-ui";
    CatalogNode n;n.kind="sequence";n.schema="public";n.object=n.name="owned_sequence";
    SourceDefinition definition;definition.node=n;definition.exists=true;
    definition.sql="CREATE SEQUENCE public.owned_sequence START WITH 1 INCREMENT BY 1;";
    definition.creationContext={{"editSql","ALTER SEQUENCE public.owned_sequence INCREMENT BY 1;"}};
    SourcePane pane(profile,n,true);pane.acceptDefinition(definition);
    QCOMPARE(pane.editor->toPlainText(),sequenceEditSql(definition));QVERIFY(!pane.dirty());QVERIFY(!pane.save->isEnabled());
    QVERIFY(!pane.editor->toPlainText().contains("START WITH"));
    pane.editor->setPlainText("ALTER SEQUENCE public.owned_sequence INCREMENT BY 3;");
    QVERIFY(pane.dirty());QVERIFY(pane.save->isEnabled());
    SourcePane restored(profile,n,true);restored.restoreState(pane.sessionState());
    QCOMPARE(restored.editor->toPlainText(),pane.editor->toPlainText());QVERIFY(restored.dirty());
    QCOMPARE(restored.baseline.sql,definition.sql);
    profile.readOnly=true;SourcePane readonly(profile,n,true);readonly.acceptDefinition(definition);
    readonly.editor->setPlainText("ALTER SEQUENCE public.owned_sequence INCREMENT BY 3;");QVERIFY(!readonly.save->isEnabled());
    profile.readOnly=false;profile.driver=DatabaseKind::DuckDb;SourcePane immutable(profile,n,true);immutable.acceptDefinition(definition);
    QVERIFY(immutable.editor->isReadOnly());QVERIFY(!immutable.save->isEnabled());
    profile.driver=DatabaseKind::SQLServer;profile.version=DatabaseVersion::SQLServer2008;
    SourcePane unavailable(profile,n,false);unavailable.restoreState(pane.sessionState());
    QCOMPARE(unavailable.editor->toPlainText(),pane.editor->toPlainText());QVERIFY(unavailable.editor->isReadOnly());QVERIFY(!unavailable.save->isEnabled());
    profile.driver=DatabaseKind::PolarDbX;profile.version=DatabaseVersion::Auto;
    definition.creationContext["alterSupported"]=false;
    SourcePane timed(profile,n,true);timed.acceptDefinition(definition);
    QVERIFY(timed.editor->isReadOnly());QVERIFY(!timed.save->isEnabled());
    SourcePane timedRestored(profile,n,true);timedRestored.restoreState(timed.sessionState());
    QVERIFY(timedRestored.editor->isReadOnly());QVERIFY(!timedRestored.save->isEnabled());
}

void UiTest::sequenceObjectListSupportsCreateDeleteAndReadOnlyEngines() {
    using namespace quesail;
    CatalogNode folder;folder.kind="sequences";folder.schema="main";folder.name="序列";
    CatalogNode n=folder;n.kind="sequence";n.name=n.object="owned_sequence";n.expandable=false;
    ConnectionProfile profile;profile.id="owned-sequences";profile.driver=DatabaseKind::DuckDb;
    ObjectsPane pane;pane.setContext(profile,folder);pane.setNodes({n},true);pane.show();
    auto* create=pane.findChild<QToolButton*>("newBrowserObject");QVERIFY(create);QVERIFY(create->isEnabled());QCOMPARE(create->text(),"新建序列");
    auto* grid=pane.findChild<QTableView*>();QVERIFY(grid);grid->selectRow(0);
    auto* remove=pane.findChild<QToolButton*>("deleteBrowserObject");QVERIFY(remove);QVERIFY(remove->isEnabled());
    QVERIFY(pane.definitionOnly());
    profile.readOnly=true;pane.setContext(profile,folder);QVERIFY(!create->isEnabled());QVERIFY(!remove->isEnabled());
}

void UiTest::redisNavigationOpensIndependentLogicalDatabases() {
    using namespace quesail;
    const int port = qEnvironmentVariableIntValue("QUESAIL_TEST_REDIS_LOGICAL_DB_PORT");
    if (!port || !availableDrivers().contains(DatabaseKind::Redis)) QSKIP("需要临时 Redis 多库实例");

    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    ConnectionProfile profile;
    profile.id = "redis-logical-databases";
    profile.name = "Redis 测试连接";
    profile.driver = DatabaseKind::Redis;
    profile.host = "127.0.0.1";
    profile.port = port;
    profile.database = "8";
    profile.tls = false;
    profile.credentialSource = CredentialSource::Passwordless;
    {
        auto seed = profile;
        seed.database = "0";
        auto zero = connectDatabase(seed);
        QVERIFY(zero->execute("SET nav:zero one", {}, cancellation()).error.isEmpty());
        auto eight = connectDatabase(profile);
        QVERIFY(eight->execute("SET nav:eight '{\"ready\":true}'", {}, cancellation()).error.isEmpty());
        QVERIFY(eight->execute("SET nav:second second", {}, cancellation()).error.isEmpty());
        QVERIFY(eight->execute("SET nav:third third", {}, cancellation()).error.isEmpty());
    }
    ProfileStore(localStorePath(directory.path())).saveWorkspace({{profile}, {}});
    MainWindow window(withSqliteFixture(directory.path()));
    window.show();
    auto *navigation = window.findChild<NavigationPane *>();
    auto *tree = window.findChild<QTreeWidget *>("connectionTree");
    auto *tabs = window.findChild<QTabWidget *>("queryTabs");
    QVERIFY(navigation && tree && tabs);
    auto *root = navigation->connectionItem(profile.id);
    QVERIFY(root);
    navigation->openConnection(root);
    QTRY_COMPARE(root->childCount(), 21);
    QCOMPARE(root->child(20)->text(0), QString("用户与权限"));
    QCOMPARE(root->child(0)->text(0), QString("db0"));
    QCOMPARE(root->child(2)->text(0), QString("db2"));
    QCOMPARE(root->child(10)->text(0), QString("db10"));
    QCOMPARE(root->child(19)->text(0), QString("db19"));
    QCOMPARE(root->child(0)->data(0, Qt::AccessibleDescriptionRole).toString(), QString("1"));
    QVERIFY(root->child(1)->data(0, Qt::AccessibleDescriptionRole).toString().isEmpty());

    auto *zero = root->child(0);
    tree->itemDoubleClicked(zero, 0);
    auto *zeroBrowser = dynamic_cast<RedisBrowserPane *>(tabs->currentWidget());
    QVERIFY(zeroBrowser);
    QCOMPARE(zeroBrowser->database, QString("0"));
    QVERIFY(zero->isExpanded());
    QCOMPARE(zero->childCount(), 1);
    QCOMPARE(zero->child(0)->text(0), QString("查询"));

    auto *eight = root->child(8);
    tree->itemDoubleClicked(eight, 0);
    auto *eightBrowser = dynamic_cast<RedisBrowserPane *>(tabs->currentWidget());
    QVERIFY(eightBrowser && eightBrowser != zeroBrowser);
    QCOMPARE(eightBrowser->database, QString("8"));
    auto *zeroKeys = zeroBrowser->findChild<QTreeWidget *>("redisKeyResults");
    auto *eightKeys = eightBrowser->findChild<QTreeWidget *>("redisKeyResults");
    QVERIFY(zeroKeys && eightKeys);
    QTRY_COMPARE(zeroKeys->findItems("nav:zero", Qt::MatchExactly | Qt::MatchRecursive).size(), 1);
    QTRY_COMPARE(eightKeys->findItems("nav:eight", Qt::MatchExactly | Qt::MatchRecursive).size(), 1);
    QVERIFY(zeroKeys->findItems("nav:eight", Qt::MatchExactly | Qt::MatchRecursive).isEmpty());
    QCOMPARE(eightKeys->findItems("nav:eight", Qt::MatchExactly | Qt::MatchRecursive).first()->text(1), QString("STRING"));

    auto *json = eightBrowser->findChild<QToolButton *>("redisFormatJson");
    QVERIFY(json);
    eightKeys->setCurrentItem(eightKeys->findItems("nav:eight", Qt::MatchExactly | Qt::MatchRecursive).first());
    QTRY_VERIFY(json->isVisible());
    json->click();
    if (!qEnvironmentVariableIsEmpty("QUESAIL_REDIS_NAVIGATION_SCREENSHOT"))
        QVERIFY(window.grab().save(qEnvironmentVariable("QUESAIL_REDIS_NAVIGATION_SCREENSHOT")));
    tree->itemDoubleClicked(eight->child(0), 0);
    auto *query = dynamic_cast<RedisConsolePane *>(tabs->currentWidget());
    QVERIFY(query);
    QCOMPARE(query->database, QString("8"));
    QCOMPARE(tabs->tabText(tabs->currentIndex()), QString("db8 · 命令行"));
    QVERIFY(!query->findChild<SqlEditor *>());
    auto *standalone = query->findChild<QLineEdit *>("redisInlineInput");
    auto *standaloneOutput = query->findChild<QPlainTextEdit *>("redisInlineConsole");
    auto *standaloneRun = query->findChild<QAbstractButton *>("redisInlineRun");
    QVERIFY(standalone && standaloneOutput && standaloneRun);
    standalone->setText("PING");
    standaloneRun->click();
    QTRY_VERIFY(standaloneOutput->toPlainText().contains("PONG"));
    if (!qEnvironmentVariableIsEmpty("QUESAIL_REDIS_CONSOLE_SCREENSHOT"))
        QVERIFY(window.grab().save(qEnvironmentVariable("QUESAIL_REDIS_CONSOLE_SCREENSHOT")));
    QTest::keyClick(standalone, Qt::Key_Up);
    QCOMPARE(standalone->text(), QString("PING"));
    standalone->setText("GET nav:eight");
    QCOMPARE(query->sessionState()["commandDraft"].toString(), QString("GET nav:eight"));
    standalone->setText("AUTH private");
    QVERIFY(query->sessionState()["commandDraft"].toString().isEmpty());
    tabs->setCurrentWidget(eightBrowser);
    auto *detail = eightBrowser->findChild<QTableView *>("redisKeyDetails");
    QVERIFY(detail);
    QSignalSpy resets(detail->model(), &QAbstractItemModel::modelReset);
    const auto keyItem = [eightKeys](const QString &name) {
        return eightKeys->findItems(name, Qt::MatchExactly | Qt::MatchRecursive).value(0);
    };
    QVERIFY(keyItem("nav:second") && keyItem("nav:third"));
    eightKeys->setCurrentItem(keyItem("nav:second"));
    eightKeys->setCurrentItem(keyItem("nav:third"));
    QCOMPARE(resets.size(), 0);
    QCOMPARE(detail->model()->index(0, 0).data().toString(), QString("{\"ready\":true}"));
    QTRY_COMPARE(detail->model()->index(0, 0).data().toString(), QString("third"));
    QCOMPARE(resets.size(), 1);

    auto *work = eightBrowser->findChild<QTabWidget *>("redisWorkspaceTools");
    QVERIFY(work);
    QCOMPARE(work->count(), 4);
    work->setCurrentIndex(1);
    auto *input = work->findChild<QLineEdit *>("redisInlineInput");
    auto *output = work->findChild<QPlainTextEdit *>("redisInlineConsole");
    auto *prompt = work->findChild<QLabel *>("redisInlinePrompt");
    auto *hint = work->findChild<QLabel *>("redisInlineHint");
    auto *popup = work->findChild<QListWidget *>("redisInlineSuggestions");
    QVERIFY(input);
    QVERIFY(output);
    QVERIFY(prompt);
    QVERIFY(hint);
    QVERIFY(popup);
    window.activateWindow();
    input->setFocus();
    QTRY_VERIFY_WITH_TIMEOUT(input->hasFocus(), 3000);
    auto *completion = input->findChild<SqlCompletionController *>();
    QVERIFY(completion);
    QSignalSpy ready(completion, &SqlCompletionController::ready);
    QTest::keyClicks(input, "GET nav:e");
    QTRY_VERIFY_WITH_TIMEOUT(!ready.isEmpty(), 4000);
    const auto offered = qvariant_cast<EditorCompletionResult>(ready.last().first());
    QCOMPARE(offered.status, QString("GET key"));
    QCOMPARE(offered.items.size(), 1);
    QTRY_VERIFY_WITH_TIMEOUT(popup->isVisible(), 4000);
    QTRY_COMPARE(hint->text(), QString("GET key"));
    QTest::keyClick(input, Qt::Key_Return);
    QCOMPARE(input->text().trimmed(), QString("GET \"nav:eight\""));
    auto *run = work->findChild<QAbstractButton *>("redisInlineRun");
    QVERIFY(run);
    run->click();
    QTRY_VERIFY(output->toPlainText().contains("{\"ready\":true}"));
    input->setFocus();
    QTest::keyClicks(input, "SELE");
    QTRY_VERIFY(popup->isVisible());
    QCOMPARE(popup->currentItem()->text(), QString("SELECT"));
    QTest::keyClick(input, Qt::Key_Return);
    QCOMPARE(input->text().trimmed(), QString("SELECT"));
    QTest::keyClicks(input, "0");
    run->click();
    QTRY_VERIFY(output->toPlainText().contains("固定在当前逻辑库 db8"));
    QCOMPARE(prompt->text(), QString("db8>"));
    QCOMPARE(eightBrowser->database, QString("8"));
    for (const auto &command : {QStringLiteral("FLUSHDB"), QStringLiteral("fLuShAlL aSyNc")}) {
        input->setText(command);
        bool prompted = false;
        bool defaultedToCancel = false;
        QString message;
        QTimer::singleShot(0, &window, [&] {
            auto *dialog = qobject_cast<quesail::ui::MessageDialog *>(QApplication::activeModalWidget());
            if (!dialog) return;
            prompted = true;
            message = dialog->text();
            auto *cancel = dialog->button(QMessageBox::Cancel);
            defaultedToCancel = cancel->isDefault();
            cancel->click();
        });
        run->click();
        QVERIFY(prompted);
        QVERIFY(defaultedToCancel);
        QVERIFY(message.contains(command.section(' ', 0, 0).toUpper()));
        QVERIFY(message.contains(command == "FLUSHDB" ? "db8" : "所有逻辑库"));
        QVERIFY(output->toPlainText().contains("已取消清库"));
    }
    input->setText("EXISTS nav:eight");
    run->click();
    QTRY_VERIFY(output->toPlainText().trimmed().endsWith("\n1"));

    work->setCurrentIndex(2);
    auto *pubConnect = work->findChild<QAbstractButton *>("redisPubConnect");
    auto *pubStatus = work->findChild<QLabel *>("redisPubStatus");
    auto *pubChannel = work->findChild<QLineEdit *>("redisPubChannel");
    auto *subscribe = work->findChild<QAbstractButton *>("redisSubscribe");
    auto *publishChannel = work->findChild<QLineEdit *>("redisPublishChannel");
    auto *publishMessage = work->findChild<QLineEdit *>("redisPublishMessage");
    auto *publish = work->findChild<QAbstractButton *>("redisPublish");
    auto *messages = work->findChild<QTableView *>("redisMessageResults");
    QVERIFY(pubConnect && pubStatus && pubChannel && subscribe && publishChannel && publishMessage && publish && messages);
    pubConnect->click();
    QTRY_COMPARE(pubStatus->text(), QString("已连接"));
    pubChannel->setText("nav:workspace-test");
    subscribe->click();
    QTRY_COMPARE(pubStatus->text(), QString("已订阅"));
    publishChannel->setText(pubChannel->text());
    publishMessage->setText("owned-message");
    publish->click();
    QTRY_COMPARE(messages->model()->index(0, 3).data().toString(), QString("owned-message"));
    pubConnect->click();
    QCOMPARE(pubStatus->text(), QString("未连接"));

    work->setCurrentIndex(3);
    auto *slow = work->findChild<QAbstractButton *>("redisLoadSlowLog");
    auto *slowRows = work->findChild<QTableView *>("redisSlowLogResults");
    QVERIFY(slow && slowRows);
    slow->click();
    QTRY_COMPARE(slowRows->model()->columnCount(), 6);
    QVERIFY(slowRows->model()->rowCount() > 0);
}

void UiTest::redisValueFormatsUseOriginalBytes() {
    using namespace quesail::ui;
    const auto data = QByteArray::fromHex("0080ff");
    const auto hex = formatRedisValue(data, RedisDecoding::None, RedisValueFormat::Hex);
    QVERIFY(hex.error.isEmpty());
    QVERIFY(hex.text.contains("00 80 ff"));
    const auto base64 = formatRedisValue(data, RedisDecoding::None, RedisValueFormat::Base64);
    QCOMPARE(base64.text, QString("AID/"));
    const auto packed = formatRedisValue(QByteArray::fromHex("81a17801"), RedisDecoding::MessagePack,
                                         RedisValueFormat::Json);
    QVERIFY(packed.error.isEmpty());
    QVERIFY(packed.text.contains("\"x\": 1"));
    const auto javaJson = formatRedisValue(
        QByteArray::fromHex("efbbbf") + "{\"number\":9223372036854775807L,\"label\":\"8L\",\"items\":[-2L]}",
        RedisDecoding::None, RedisValueFormat::Json);
    QVERIFY2(javaJson.error.isEmpty(), qPrintable(javaJson.error));
    QVERIFY(javaJson.text.contains("\"number\": 9223372036854775807"));
    QVERIFY(javaJson.text.contains("\"label\": \"8L\""));
    QVERIFY(javaJson.text.contains("-2"));
    const auto nestedJson = formatRedisValue("\"{\\\"value\\\":1}\"", RedisDecoding::None, RedisValueFormat::Json);
    QVERIFY(nestedJson.text.contains("\"value\": 1"));
    QVERIFY(!formatRedisValue("{\"value\":trueL}", RedisDecoding::None, RedisValueFormat::Json).error.isEmpty());
    if (redisCompressionAvailable()) {
        const auto compressed = QByteArray::fromHex("789cab564a54b232ac0500082a0209");
        QCOMPARE(formatRedisValue(compressed, RedisDecoding::Zlib, RedisValueFormat::Utf8).text,
                 QString("{\"a\":1}"));
    }
    QCOMPARE(formatRedisValue("a:1:{i:0;s:1:\"x\";}", RedisDecoding::PhpSerialize, RedisValueFormat::Utf8).text,
             QString("[\"x\"]"));
    QCOMPARE(formatRedisValue(QByteArray::fromHex("80044b012e"), RedisDecoding::Pickle, RedisValueFormat::Utf8).text,
             QString("1"));
    QCOMPARE(formatRedisValue(QByteArray::fromHex("aced000574000161"), RedisDecoding::JavaSerialized, RedisValueFormat::Utf8).text,
             QString("\"a\""));
    QVERIFY(!formatRedisValue("<!DOCTYPE x><x/>", RedisDecoding::None, RedisValueFormat::Xml).error.isEmpty());
    QVERIFY(!formatRedisValue("not gzip", RedisDecoding::Gzip, RedisValueFormat::Utf8).error.isEmpty());
}

void UiTest::redisP0BrowserScansAndPreviewsOwnedKeys() {
    using namespace quesail;
    const int port = qEnvironmentVariableIntValue("QUESAIL_TEST_REDIS_P0_PORT");
    if (!port || !availableDrivers().contains(DatabaseKind::Redis)) QSKIP("需要临时 Redis P0 测试实例");
    ConnectionProfile profile;
    profile.id = "redis-p0-ui";
    profile.name = "Redis 测试连接";
    profile.driver = DatabaseKind::Redis;
    profile.host = "127.0.0.1";
    profile.port = port;
    profile.database = "5";
    profile.tls = false;
    profile.credentialSource = CredentialSource::Passwordless;
    auto database = connectDatabase(profile);
    const auto seed = database->execute("SET view:p0:json '{\"ready\":true}'", {}, cancellation());
    QVERIFY2(seed.error.isEmpty(), qPrintable(seed.error));
    QueryService service;
    RedisBrowserPane pane(profile, service, [profile] { return std::optional{profile}; }, [](QVector<QByteArray>) {}, nullptr);
    pane.resize(1050, 620);
    pane.show();

    auto *pattern = pane.findChild<QLineEdit *>("redisKeyPattern");
    auto *tree = pane.findChild<QTreeWidget *>("redisKeyResults");
    auto *results = pane.findChild<QTableView *>("redisKeyDetails");
    auto *json = pane.findChild<QToolButton *>("redisFormatJson");
    auto *toggle = pane.findChild<QCheckBox *>("redisPrefixTree");
    QVERIFY(pattern && tree && results && json && toggle);

    pattern->setText("view:p0:*");
    pane.startScan();
    QTRY_COMPARE_WITH_TIMEOUT(tree->topLevelItemCount(), 1, 6000);
    auto *item = tree->topLevelItem(0);
    QCOMPARE(item->text(0), QString("view:p0:json"));
    tree->setCurrentItem(item);
    QTRY_COMPARE_WITH_TIMEOUT(results->model()->rowCount(), 1, 6000);
    QCOMPARE(results->model()->index(0, 0).data().toString(), QString("{\"ready\":true}"));
    QVERIFY(json->isVisible());
    toggle->setChecked(true);
    QCOMPARE(tree->topLevelItem(0)->text(0), QString("view:"));
    QCOMPARE(tree->topLevelItem(0)->child(0)->text(0), QString("p0:"));
    QCOMPARE(pane.sessionState()["pattern"].toString(), QString("view:p0:*"));

    QVERIFY(database->execute("SET view:other:keep 1", {}, cancellation()).error.isEmpty());
    pattern->setText("view:*");
    pane.startScan();
    QTRY_COMPARE(tree->findItems("other:", Qt::MatchExactly | Qt::MatchRecursive).size(), 1);
    auto *root = tree->topLevelItem(0);
    root->setExpanded(true);
    auto *prefix = tree->findItems("p0:", Qt::MatchExactly | Qt::MatchRecursive).value(0);
    QVERIFY(prefix && !prefix->icon(3).isNull() && !prefix->icon(4).isNull());
    QVERIFY(database->execute("DEL view:p0:json", {}, cancellation()).error.isEmpty());
    QVERIFY(database->execute("SET view:p0:fresh 1", {}, cancellation()).error.isEmpty());
    const auto hit = [&](int column) {
        const auto rootIndex = tree->model()->index(0, 0);
        const auto prefixIndex = tree->model()->index(root->indexOfChild(prefix), column, rootIndex);
        return tree->visualRect(prefixIndex).center();
    };
    QTest::mouseClick(tree->viewport(), Qt::LeftButton, Qt::NoModifier, hit(4));
    QTRY_COMPARE(tree->findItems("fresh", Qt::MatchExactly | Qt::MatchRecursive).size(), 1);
    QCOMPARE(tree->findItems("other:", Qt::MatchExactly | Qt::MatchRecursive).size(), 1);
    QVERIFY(tree->findItems("json", Qt::MatchExactly | Qt::MatchRecursive).isEmpty());
    root = tree->topLevelItem(0);
    prefix = tree->findItems("p0:", Qt::MatchExactly | Qt::MatchRecursive).value(0);
    QVERIFY(root && prefix && root->isExpanded());
    QTest::mouseClick(tree->viewport(), Qt::LeftButton, Qt::NoModifier, hit(3));
    QTRY_COMPARE(pattern->text(), QString("view:p0:*"));
    QTRY_COMPARE(tree->findItems("fresh", Qt::MatchExactly | Qt::MatchRecursive).size(), 1);
    QVERIFY(tree->findItems("other:", Qt::MatchExactly | Qt::MatchRecursive).isEmpty());
    if (!qEnvironmentVariableIsEmpty("QUESAIL_REDIS_P0_SCREENSHOT"))
        QVERIFY(pane.grab().save(qEnvironmentVariable("QUESAIL_REDIS_P0_SCREENSHOT")));
    pane.disconnect();
}

void UiTest::redisP23ToolsOwnedDiagnosticsAndBackup() {
    using namespace quesail;
    const int port = qEnvironmentVariableIntValue("QUESAIL_TEST_REDIS_P123_PORT");
    if (!port || !availableDrivers().contains(DatabaseKind::Redis)) QSKIP("需要临时 Redis P1–P3 实例");
    ConnectionProfile profile;
    profile.id = "redis-p123-tools-ui";
    profile.name = "测试工具";
    profile.driver = DatabaseKind::Redis;
    profile.tls = false;
    profile.host = "127.0.0.1";
    profile.port = port;
    profile.database = "7";
    auto db = connectDatabase(profile);
    QVERIFY(db->execute("SET ui:p123:backup fixture-value PX 90000", {}, cancellation()).error.isEmpty());

    QueryService service;
    QWidget parent;
    parent.show();
    openRedisTools(&parent, service, profile.id, profile.name, profile.database, false,
                   {"ui:p123:backup"}, [profile] { return std::optional{profile}; });
    auto *dialog = parent.findChild<QDialog *>("redisTools");
    QVERIFY(dialog);
    auto *tabs = dialog->findChild<QTabWidget *>("redisToolsTabs");
    auto *results = dialog->findChild<QTableView *>("redisToolsResults");
    QVERIFY(tabs && results);
    auto findButton = [dialog](const QString &name) {
        auto *button = dialog->findChild<QAbstractButton *>(name);
        Q_ASSERT(button);
        return button;
    };
    findButton("redisMetrics")->click();
    QTRY_VERIFY(results->model()->rowCount() > 5);

    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    auto path = directory.filePath("backup.json");
    tabs->setCurrentIndex(1);
    QTimer answer;
    bool previewed = false;
    int fileDialogs = 0;
    QPointer<QWidget> lastModal;
    QElapsedTimer modalAge;
    connect(&answer, &QTimer::timeout, this, [&] {
        auto *modal = QApplication::activeModalWidget();
        if (modal != lastModal) {
            lastModal = modal;
            modalAge.start();
            if (qobject_cast<QFileDialog *>(modal)) ++fileDialogs;
        }
        if (modal && modalAge.elapsed() > 4000) {
            modal->close();
        } else if (auto *file = qobject_cast<QFileDialog *>(modal)) {
            const QFileInfo selected(path);
            if (file->directory() != selected.dir()) file->setDirectory(selected.absolutePath());
            file->selectFile(selected.fileName());
            QMetaObject::invokeMethod(file, "accept");
        } else if (modal && modal->windowTitle() == "预览 Redis 导入") {
            previewed = true;
            auto *buttons = modal->findChild<QDialogButtonBox *>();
            buttons->button(QDialogButtonBox::Apply)->click();
        }
    });
    answer.start(20);
    findButton("redisExportJson")->click();
    QCOMPARE(fileDialogs, 1);
    QTRY_VERIFY(QFile::exists(path));
    QVERIFY(db->execute("DEL ui:p123:backup", {}, cancellation()).error.isEmpty());
    findButton("redisImportJson")->click();
    QTRY_VERIFY(previewed);
    QTRY_COMPARE(results->model()->index(0, 1).data().toString(), QString("已应用"));
    const auto restored = db->redisPreview("ui:p123:backup", {}, cancellation());
    QCOMPARE(restored.rows.first().first().toString(), QString("fixture-value"));
    QVERIFY(restored.redisTtlMs && *restored.redisTtlMs > 0);

    const auto rdb = qEnvironmentVariable("QUESAIL_TEST_REDIS_RDB_PATH");
    if (!rdb.isEmpty()) {
        QVERIFY(db->execute("DEL rdb:fixture", {}, cancellation()).error.isEmpty());
        path = rdb;
        previewed = false;
        findButton("redisRestoreRdb")->click();
        QTRY_VERIFY_WITH_TIMEOUT(previewed, 10000);
        QTRY_COMPARE(results->model()->index(0, 1).data().toString(), QString("已应用"));
        QCOMPARE(db->redisPreview("rdb:fixture", {}, cancellation()).rows.first().first().toString(),
                 QString("verification"));
    }

    answer.stop();
    dialog->close();
}

void UiTest::redisRowDeleteTargetsClickedKeyAndPrefix() {
    using namespace quesail;
    const int port = qEnvironmentVariableIntValue("QUESAIL_TEST_REDIS_P0_PORT");
    if (!port || !availableDrivers().contains(DatabaseKind::Redis)) QSKIP("需要临时 Redis 删除测试实例");
    ConnectionProfile profile;
    profile.id = "owned-redis-row-delete";
    profile.name = "Redis 删除测试";
    profile.driver = DatabaseKind::Redis;
    profile.host = "127.0.0.1";
    profile.port = port;
    profile.database = "5";
    profile.tls = false;
    profile.credentialSource = CredentialSource::Passwordless;
    auto db = connectDatabase(profile);
    const auto token = cancellation();
    for (const auto &key : QStringList{"delete:group:a", "delete:group:b", "delete:keep:x"})
        QVERIFY(db->execute("SET " + key + " owned", {}, token).error.isEmpty());

    QueryService service;
    RedisBrowserPane pane(profile, service, [profile] { return std::optional{profile}; }, [](QVector<QByteArray>) {}, nullptr);
    pane.resize(1050, 620);
    pane.show();
    auto *tree = pane.findChild<QTreeWidget *>("redisKeyResults");
    auto *pattern = pane.findChild<QLineEdit *>("redisKeyPattern");
    auto *treeMode = pane.findChild<QCheckBox *>("redisPrefixTree");
    auto *status = pane.findChild<QLabel *>("redisBrowserStatus");
    QVERIFY(tree && pattern && treeMode && status);
    pattern->setText("delete:*");
    pane.startScan();
    QTRY_COMPARE(tree->topLevelItemCount(), 3);
    const auto item = [&](const QString &label) {
        return tree->findItems(label, Qt::MatchExactly | Qt::MatchRecursive).value(0);
    };
    const auto exists = [&](const QString &key) {
        return db->execute("EXISTS " + key, {}, token).rows.value(0).value(1).toInt();
    };

    QTimer answer;
    QString scope;
    bool accept = false;
    qsizetype confirmations = 0;
    connect(&answer, &QTimer::timeout, &pane, [&] {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!dialog || dialog->windowTitle() != "确认删除 Redis 键") return;
        ++confirmations;
        for (auto *label : dialog->findChildren<QLabel *>())
            if (label->text().startsWith("删除范围为")) scope = label->text();
        auto *buttons = dialog->findChild<QDialogButtonBox *>();
        buttons->button(accept ? QDialogButtonBox::Apply : QDialogButtonBox::Cancel)->click();
    });
    answer.start(15);
    const auto clickAction = [&](const QModelIndex &index) {
        QTest::mouseClick(tree->viewport(), Qt::LeftButton, Qt::NoModifier, tree->visualRect(index).center());
    };
    auto *first = item("delete:group:a");
    auto *survivor = item("delete:keep:x");
    QVERIFY(first && survivor && !first->icon(5).isNull());
    tree->setCurrentItem(survivor);
    auto *details = pane.findChild<QTableView *>("redisKeyDetails");
    QVERIFY(details);
    QTRY_COMPARE(details->model()->index(0, 0).data().toString(), QString("owned"));
    clickAction(tree->model()->index(tree->indexOfTopLevelItem(first), 5));
    QTRY_COMPARE(confirmations, 1);
    QVERIFY(scope.contains("键 delete:group:a"));
    QCOMPARE(exists("delete:group:a"), 1);
    QCOMPARE(tree->currentItem(), survivor);

    accept = true;
    clickAction(tree->model()->index(tree->indexOfTopLevelItem(first), 5));
    QTRY_COMPARE(confirmations, 2);
    QTRY_VERIFY(status->text().contains("已删除 1 个 Redis 键"));
    QVERIFY(!item("delete:group:a") && item("delete:group:b") && item("delete:keep:x"));
    QCOMPARE(exists("delete:group:a"), 0);
    QCOMPARE(exists("delete:keep:x"), 1);

    treeMode->setChecked(true);
    auto *root = item("delete:");
    auto *folder = item("group:");
    QVERIFY(root && folder && !folder->icon(5).isNull());
    root->setExpanded(true);
    folder->setExpanded(true);
    const auto rootIndex = tree->model()->index(tree->indexOfTopLevelItem(root), 0);
    const auto folderRow = root->indexOfChild(folder);
    const auto folderIndex = tree->model()->index(folderRow, 0, rootIndex);
    const auto searchAction = tree->model()->index(folderRow, 3, rootIndex);
    const auto refreshAction = tree->model()->index(folderRow, 4, rootIndex);
    const auto deleteAction = tree->model()->index(folderRow, 5, rootIndex);
    const auto hasGlyph = [&](const QModelIndex &index) {
        const auto region = tree->visualRect(index).adjusted(2, 2, -2, -2);
        const auto image = tree->viewport()->grab(region).toImage();
        if (image.isNull()) return false;
        const auto background = image.pixel(0, 0);
        for (int y = 0; y < image.height(); ++y) {
            for (int x = 0; x < image.width(); ++x) {
                const auto pixel = image.pixel(x, y);
                if (qAbs(qRed(pixel) - qRed(background)) > 48 ||
                    qAbs(qGreen(pixel) - qGreen(background)) > 48 ||
                    qAbs(qBlue(pixel) - qBlue(background)) > 48) return true;
            }
        }
        return false;
    };
    const QPoint blank(8, tree->viewport()->height() - 5);
    QTest::mouseMove(tree->viewport(), blank);
    QTRY_VERIFY(hasGlyph(searchAction) && !hasGlyph(refreshAction) && !hasGlyph(deleteAction));
    QTest::mouseMove(tree->viewport(), tree->visualRect(folderIndex).center());
    QTRY_VERIFY(hasGlyph(refreshAction) && hasGlyph(deleteAction));
    QTest::mouseMove(tree->viewport(), blank);
    QTRY_VERIFY(!hasGlyph(refreshAction) && !hasGlyph(deleteAction));
    QTest::mouseMove(tree->viewport(), tree->visualRect(folderIndex).center());
    if (!qEnvironmentVariableIsEmpty("QUESAIL_REDIS_ROW_DELETE_SCREENSHOT"))
        QVERIFY(pane.grab().save(qEnvironmentVariable("QUESAIL_REDIS_ROW_DELETE_SCREENSHOT")));
    clickAction(deleteAction);
    QTRY_COMPARE(confirmations, 3);
    QVERIFY(scope.contains("前缀 delete:group: 下已加载的 1 个键"));
    QTRY_VERIFY(!item("group:") && item("keep:"));
    QCOMPARE(exists("delete:group:b"), 0);
    QCOMPARE(exists("delete:keep:x"), 1);
    answer.stop();

    auto readOnly = profile;
    readOnly.id += "-readonly";
    readOnly.readOnly = true;
    RedisBrowserPane readOnlyPane(readOnly, service, [readOnly] { return std::optional{readOnly}; },
                                   [](QVector<QByteArray>) {}, nullptr);
    auto *readOnlyTree = readOnlyPane.findChild<QTreeWidget *>("redisKeyResults");
    QVERIFY(readOnlyTree && readOnlyTree->isColumnHidden(5));
}

void UiTest::sshConnectionUsesDedicatedSettings() {
    using namespace quesail;
    QueryService service;
    ConnectionDialog dialog({}, false, {}, service, nullptr, true);
    dialog.show();
    auto* search = dialog.findChild<QLineEdit*>("connectionTypeSearch");
    QVERIFY(search);
    search->setText("SSH");
    auto* card = dialog.findChild<QToolButton*>("choose_ssh");
    QVERIFY(card && card->isVisible());
    QVERIFY(!card->icon().isNull());
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    const auto retina = card->icon().pixmap(QSize(52, 52), 2.0);
    QCOMPARE(retina.size(), QSize(104, 104));
    QCOMPARE(retina.devicePixelRatio(), 2.0);
#endif
    if (!qEnvironmentVariableIsEmpty("QUESAIL_SSH_CARD_SCREENSHOT"))
        QVERIFY(card->grab().save(qEnvironmentVariable("QUESAIL_SSH_CARD_SCREENSHOT")));
    card->click();
    auto* next = dialog.findChild<QPushButton*>("connectionNext");
    QVERIFY(next && next->isEnabled());
    next->click();
    auto* tabs = dialog.findChild<QTabWidget*>("connectionSettingsTabs");
    QCOMPARE(tabs->count(), 3);
    QCOMPARE(tabs->tabText(0), QString("SSH"));
    QCOMPARE(tabs->tabText(1), QString("端口转发"));
    QCOMPARE(tabs->tabText(2), QString("备注"));
    QVERIFY(dialog.findChild<QLineEdit*>("connectionName")->isVisible());
    auto* host = dialog.findChild<QLineEdit*>("connection_sshHost");
    auto* user = dialog.findChild<QLineEdit*>("connection_sshUser");
    auto* port = dialog.findChild<QSpinBox*>("connection_sshPort");
    QVERIFY(host && user && port);
    host->setText("owned.example");
    user->setText("fixture");
    QCOMPARE(port->value(), 22);
    QVERIFY(!dialog.findChild<QWidget*>("connection_useSsh")->isVisible());
    QVERIFY(!dialog.findChild<QLineEdit*>("connectionPassword")->isVisible());
    const auto profile = dialog.profile();
    QCOMPARE(profile.driver, DatabaseKind::Ssh);
    QCOMPARE(profile.host, QString("owned.example"));
    QCOMPARE(profile.ssh.host, profile.host);
    QCOMPARE(profile.ssh.user, QString("fixture"));
    QCOMPARE(profile.port, 22);
    QVERIFY(profile.ssh.enabled);
    auto* auth = dialog.findChild<QComboBox*>("connection_sshAuthentication");
    auth->setCurrentIndex(int(SshAuthentication::Agent));
    QVERIFY(!dialog.findChild<QLineEdit*>("connection_sshPassword")->isVisible());
    const auto actions = nodeActions("connection", false, DatabaseKind::Ssh);
    QVERIFY(actions.contains(NodeAction::Connect));
    QVERIFY(!actions.contains(NodeAction::NewQuery));
    QVERIFY(!actions.contains(NodeAction::SearchDatabase));
    const SshSessionOptions defaults{73, 12, 45, true};
    dialog.setSshDefaults(defaults);
    auto *keepAlive = dialog.findChild<QSpinBox*>("connection_sshKeepAlive");
    auto *overrides = dialog.findChild<QCheckBox*>("connection_sshOverrideDefaults");
    auto *startup = dialog.findChild<QPlainTextEdit*>("connection_sshStartupCommand");
    auto *runStartup = dialog.findChild<QCheckBox*>("connection_sshRunStartupCommand");
    QVERIFY(keepAlive && overrides && startup && runStartup);
    QCOMPARE(keepAlive->value(), 73);
    QVERIFY(!keepAlive->isEnabled());
    QVERIFY(!dialog.profile().ssh.sessionOptions.has_value());
    overrides->setChecked(true);
    QVERIFY(keepAlive->isEnabled());
    keepAlive->setValue(0);
    startup->setPlainText("cd /var/log");
    runStartup->setChecked(true);
    const auto saved = dialog.profile();
    QVERIFY(saved.ssh.sessionOptions.has_value());
    QCOMPARE(saved.ssh.sessionOptions->keepAliveSeconds, 0);
    QCOMPARE(saved.ssh.sessionOptions->connectTimeout, 12);
    QCOMPARE(saved.ssh.startupCommand, QString("cd /var/log"));
    QVERIFY(saved.ssh.runStartupCommand);
    ConnectionProfile restored;
    restored.driver = DatabaseKind::Ssh;
    readConnectionOptions(restored, connectionOptionsJson(saved));
    QVERIFY(restored.ssh == saved.ssh);
    overrides->setChecked(false);
    QCOMPARE(keepAlive->value(), 73);
    QVERIFY(!dialog.profile().ssh.sessionOptions.has_value());
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    auto preferences = loadApplicationSettings(dir.filePath("settings.json"));
    preferences.sshDefaults = defaults;
    preferences.sshCursorStyle = SshCursorStyle::Underline;
    preferences.sshCursorBlink = false;
    saveApplicationSettings(dir.filePath("settings.json"), preferences);
    const auto loaded = loadApplicationSettings(dir.filePath("settings.json"));
    QVERIFY(loaded.sshDefaults == defaults);
    QCOMPARE(loaded.sshCursorStyle, SshCursorStyle::Underline);
    QVERIFY(!loaded.sshCursorBlink);
    if (!qEnvironmentVariableIsEmpty("QUESAIL_SSH_FORM_SCREENSHOT"))
        QVERIFY(dialog.grab().save(qEnvironmentVariable("QUESAIL_SSH_FORM_SCREENSHOT")));
}

void UiTest::sshTerminalComposesChineseWithoutEditingScrollback() {
    SshTerminal terminal(nullptr);
    terminal.resize(660, 360);
    terminal.show();
    QByteArray input;
    terminal.setSender([&](QByteArray bytes) { input += bytes; });
    QVERIFY(terminal.isReadOnly());
    QVERIFY(terminal.testAttribute(Qt::WA_InputMethodEnabled));
    QVERIFY(terminal.inputMethodQuery(Qt::ImEnabled).toBool());
    terminal.output("fixture$ ");
    const auto before = terminal.toPlainText();
    const auto cursor = terminal.inputMethodQuery(Qt::ImCursorRectangle).toRect();
    QInputMethodEvent compose("zhongwen", {{QInputMethodEvent::Cursor, 8, 1, {}}});
    QCoreApplication::sendEvent(&terminal, &compose);
    QVERIFY(input.isEmpty());
    QCOMPARE(terminal.toPlainText(), before);
    QVERIFY(terminal.inputMethodQuery(Qt::ImCursorRectangle).toRect().x() > cursor.x());
    const auto chinese = QStringLiteral("中文输入");
    QInputMethodEvent commit;
    commit.setCommitString(chinese);
    QCoreApplication::sendEvent(&terminal, &commit);
    QCOMPARE(input, chinese.toUtf8());
    QCOMPARE(terminal.toPlainText(), before);
    terminal.output(input);
    QVERIFY(terminal.toPlainText().endsWith(chinese));
    terminal.setSender({});
    QVERIFY(!terminal.inputMethodQuery(Qt::ImEnabled).toBool());
}

void UiTest::sshTerminalRendersAnsiAndHandlesBackspace() {
    SshTerminal terminal(nullptr);
    terminal.resize(630, 360);
    terminal.show();
    terminal.activateWindow();
    terminal.setFocus();
    QByteArray input;
    terminal.setSender([&](QByteArray bytes) { input += bytes; });
    auto* cursorBlink = terminal.findChild<QTimer*>("sshCursorBlink");
    QVERIFY(cursorBlink);
    if (QApplication::cursorFlashTime() > 0) {
        QSignalSpy tick(cursorBlink, &QTimer::timeout);
        QTRY_VERIFY_WITH_TIMEOUT(!tick.isEmpty(), 2500);
    }
    terminal.setCursorAppearance(SshCursorStyle::Block, false);
    QVERIFY(!cursorBlink->isActive());
    terminal.output("\x1b[");
    terminal.output("1;32mGreen\x1b[0m plain\r\n");
    const auto green = terminal.document()->find("Green");
    QCOMPARE(green.charFormat().foreground().color(), QColor(quesail::activeThemeSpec().colors.success));
    QCOMPARE(green.charFormat().fontWeight(), int(QFont::Bold));
    QVERIFY(!terminal.document()->find("plain").charFormat().hasProperty(QTextFormat::ForegroundBrush));
    terminal.output("draftX\bY\x1b[K");
    QCOMPARE(terminal.toPlainText(), QString("Green plain\ndraftY"));
    QTest::keyClick(&terminal, Qt::Key_Backspace);
    QCOMPARE(input, QByteArray(1, '\x7f'));
    terminal.output("\r\x1b[2Knew");
    QVERIFY(terminal.toPlainText().endsWith("\nnew"));
}

void UiTest::sshTerminalReportsOnlyValidDirectoryHints() {
    SshTerminal terminal(nullptr);
    QList<QPair<QString, QString>> observed;
    terminal.directoryReported = [&](const QString &host, const QString &path) { observed.append({host, path}); };
    terminal.output("\x1b]7;file://example.test/spaced%20");
    terminal.output("dir/%E4%B8%AD%E6%96%87\x1b\\");
    QCOMPARE(observed.size(), 1);
    QCOMPARE(observed.first().first, QString("example.test"));
    QCOMPARE(observed.first().second, QString("/spaced dir/中文"));
    terminal.output("\x1b]7;https://example.test/ignored\a\x1b]7;file:///bad%00name\a");
    terminal.output("\x1b]7;file:///ignored?query\a\x1b]7;file://user@example.test/ignored\a");
    terminal.output(QByteArray("\x1b]7;file:///") + QByteArray(9000, 'x') + "\a");
    QCOMPARE(observed.size(), 1);
    terminal.output("\x1b]7;file:///tmp\a");
    QCOMPARE(observed.size(), 2);
    QCOMPARE(observed.last().second, QString("/tmp"));
    QByteArray input;
    terminal.setSender([&](QByteArray text) { input += text; });
    QVERIFY(!terminal.insertCommand("echo one\necho two", false));
    QVERIFY(input.isEmpty());
    QVERIFY(terminal.insertCommand("printf 你好", false));
    QCOMPARE(input, QString("printf 你好").toUtf8());
}

void UiTest::sshP1RestoresTwoHostsWithoutAutomaticLogin() {
    using namespace quesail;
    if (!sshAvailable()) QSKIP("此构建未包含 SSH");
    QTemporaryDir workspace;
    QVERIFY(workspace.isValid());
    ConnectionProfile first, second;
    first.id = "ssh-p1-alpha";
    first.name = "首个主机";
    first.driver = DatabaseKind::Ssh;
    first.ssh.enabled = true;
    first.ssh.host = "127.0.0.1";
    first.ssh.port = 1;
    first.ssh.user = "p1";
    first.ssh.runStartupCommand = true;
    first.ssh.startupCommand = "printf should-not-run";
    first.ssh.password = "local-fixture-only";
    first.credentialStorePath = localStorePath(workspace.path());
    second = first;
    second.id = "ssh-p1-beta";
    second.name = "第二个主机";
    second.ssh.host = "127.0.0.2";
    ProfileStore(first.credentialStorePath).save({first, second});
    {
        QMainWindow original;
        QTabWidget tabs;
        auto *pane = new SshPane(first, 1, {}, [] {}, {}, false, nullptr, false);
        tabs.addTab(pane, pane->tabTitle(first.name));
        auto *child = new SshPane(second, 1, {}, [] {}, {}, true, nullptr, false);
        pane->addSplit(child, Qt::Vertical);
        child->findChild<QTabWidget *>("sshWorkspaceTabs")->setCurrentIndex(1);
        child->findChild<QCheckBox *>("sftpFollowTerminal")->setChecked(true);
        WorkspaceSessionStore store(workspace.path());
        store.save(original, tabs, true);
        const auto state = store.load();
        QVERIFY(state && state->tabs);
        const auto serialized = QJsonDocument(*state->tabs).toJson();
        QVERIFY(!serialized.contains("local-fixture-only"));
        QVERIFY(!serialized.contains("should-not-run"));
    }
    MainWindow restored(withSqliteFixture(workspace.path()));
    auto *tabs = restored.findChild<QTabWidget *>("queryTabs");
    auto *pane = dynamic_cast<SshPane *>(tabs->currentWidget());
    QVERIFY(pane);
    QCOMPARE(pane->sessions().size(), 2);
    auto *splitter = pane->findChild<QSplitter *>("sshSessionSplitter");
    QCOMPARE(splitter->orientation(), Qt::Vertical);
    auto *child = pane->sessions().last();
    QCOMPARE(child->profileId, second.id);
    QCOMPARE(child->findChild<QTabWidget *>("sshWorkspaceTabs")->currentIndex(), 1);
    QVERIFY(child->findChild<QCheckBox *>("sftpFollowTerminal")->isChecked());
    QVERIFY(!child->active() && !pane->active());
    QVERIFY(pane->findChild<QLabel *>("sshStatus")->text().contains("布局已恢复"));
    QString commandTarget, feedback;
    int savedSnippets = -1;
    QTimer::singleShot(0, &restored, [&] {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        QVERIFY(dialog);
        const auto close = qScopeGuard([&] { dialog->accept(); });
        auto *input = dialog->findChild<QLineEdit *>("sshCommandInput");
        QVERIFY(input);
        commandTarget = dialog->findChild<QLabel *>("sshCommandTarget")->text();
        auto *save = dialog->findChild<QToolButton *>("sshSaveCommand");
        QVERIFY(save && save->isEnabled());
        input->setText("ls -lah");
        save->click();
        feedback = dialog->findChild<QLabel *>("sshCommandFeedback")->text();
        savedSnippets = dialog->findChild<QListWidget *>("sshCommandSnippets")->count();
    });
    splitter->widget(0)->findChild<QToolButton *>("sshCommands")->click();
    QVERIFY2(commandTarget.contains(first.ssh.host), qPrintable(commandTarget));
    QVERIFY2(feedback.isEmpty(), qPrintable(feedback));
    QCOMPARE(savedSnippets, 1);
    const auto stored = LocalStore(first.credentialStorePath).document("ssh-commands/" + first.id);
    QVERIFY(stored && stored->contains("ls -lah"));
}

void UiTest::sshWorkspaceOpensFromSavedConnection() {
    using namespace quesail;
    const int port = qEnvironmentVariableIntValue("QUESAIL_TEST_STANDALONE_SSH_PORT");
    if (!port || !sshAvailable()) QSKIP("需要临时 OpenSSH 服务器");
    QTemporaryDir workspace;
    QVERIFY(workspace.isValid());
    ConnectionProfile profile;
    profile.id = "ssh-owned";
    profile.name = "开发服务器";
    profile.driver = DatabaseKind::Ssh;
    profile.host = profile.ssh.host = "127.0.0.1";
    profile.port = profile.ssh.port = port;
    profile.user = profile.ssh.user = "quesail";
    profile.ssh.enabled = true;
    profile.ssh.hostKey = qEnvironmentVariable("QUESAIL_TEST_STANDALONE_SSH_HOST_KEY");
    const auto key = qEnvironmentVariable("QUESAIL_TEST_STANDALONE_SSH_PRIVATE_KEY");
    if (!key.isEmpty()) {
        profile.ssh.authentication = SshAuthentication::PublicKey;
        profile.ssh.keyFile = key;
    }
    ProfileStore(localStorePath(workspace.path())).save({profile});

    MainWindow window(withSqliteFixture(workspace.path()));
    window.resize(1250, 780);
    window.show();
    auto* navigation = window.findChild<NavigationPane*>("navigationPane");
    QVERIFY(navigation);
    auto* saved = navigation->connectionItem(profile.id);
    QVERIFY(saved);
    auto handleCredential = [&] {
        QTimer::singleShot(0, &window, [&] {
            auto* dialog = qobject_cast<QInputDialog*>(QApplication::activeModalWidget());
            if (!dialog) return;
            dialog->setTextValue(key.isEmpty() ? qEnvironmentVariable("QUESAIL_TEST_STANDALONE_SSH_PASSWORD") :
                qEnvironmentVariable("QUESAIL_TEST_STANDALONE_SSH_KEY_PASSPHRASE"));
            dialog->accept();
        });
    };
    handleCredential();
    navigation->openConnection(saved);
    auto* workspaceTabs = window.findChild<QTabWidget*>("queryTabs");
    auto* pane = dynamic_cast<SshPane*>(workspaceTabs->currentWidget());
    QVERIFY(pane);
    auto* tabs = pane->findChild<QTabWidget*>("sshWorkspaceTabs");
    auto* terminal = pane->findChild<QPlainTextEdit*>("sshTerminal");
    QVERIFY(tabs && terminal);
    QTRY_VERIFY_WITH_TIMEOUT(navigation->connectionOpen(profile.id), 6000);
    QTRY_VERIFY_WITH_TIMEOUT(terminal->toPlainText().contains("$"), 6000);
    QTest::keyClicks(terminal, "printf '\\033[32mquesail-%s\\033[0m\\n' 'ssh-readx");
    QTest::keyClick(terminal, Qt::Key_Backspace);
    QTest::keyClicks(terminal, "y'");
    QTest::keyClick(terminal, Qt::Key_Return);
    QTRY_VERIFY_WITH_TIMEOUT(terminal->toPlainText().contains("quesail-ssh-ready"), 6000);
    QCOMPARE(terminal->document()->find("quesail-ssh-ready").charFormat().foreground().color(),
             QColor("#277a47"));
    if (!qEnvironmentVariableIsEmpty("QUESAIL_SSH_TERMINAL_SCREENSHOT"))
        QVERIFY(pane->grab().save(qEnvironmentVariable("QUESAIL_SSH_TERMINAL_SCREENSHOT")));

    auto* bar = workspaceTabs->tabBar();
    auto invokeMenu = [&](SshPane* target, const QString &actionName) {
        QStringList actions;
        QTimer::singleShot(0, &window, [&] {
            auto* menu = bar->findChild<QMenu*>("sshWorkspaceTabMenu");
            if (!menu) return;
            for (auto* action : menu->actions()) actions << action->objectName();
            auto* choice = menu->findChild<QAction*>(actionName);
            menu->close();
            if (!choice || !choice->isEnabled()) return;
            if (actionName == "sshDuplicateSession") handleCredential();
            choice->trigger();
        });
        const auto position = bar->tabRect(workspaceTabs->indexOf(target)).center();
        QContextMenuEvent event(QContextMenuEvent::Mouse, position, bar->mapToGlobal(position));
        QCoreApplication::sendEvent(bar, &event);
        return actions;
    };
    const auto choices = invokeMenu(pane, "sshDuplicateSession");
    QVERIFY(choices.contains("sshDuplicateSession"));
    QVERIFY(choices.contains("sshDisconnectSession"));
    QVERIFY(choices.contains("sshCloseSessionTab"));
    auto* duplicate = dynamic_cast<SshPane*>(workspaceTabs->currentWidget());
    QVERIFY(duplicate && duplicate != pane);
    QCOMPARE(duplicate->profileId, pane->profileId);
    QTRY_VERIFY_WITH_TIMEOUT(duplicate->connected(), 6000);
    QVERIFY(pane->connected());
    invokeMenu(duplicate, "sshDisconnectSession");
    QVERIFY(!duplicate->connected());
    QVERIFY(navigation->connectionOpen(profile.id));
    QPointer<SshPane> closed(duplicate);
    invokeMenu(duplicate, "sshCloseSessionTab");
    QTRY_VERIFY(closed.isNull());

    workspaceTabs->setCurrentWidget(pane);
    tabs->setCurrentIndex(1);
    auto* folders = pane->findChild<QTreeWidget*>("sftpDirectoryTree");
    auto* files = pane->findChild<QTreeWidget*>("sftpFiles");
    auto* path = pane->findChild<QLineEdit*>("sftpPath");
    QVERIFY(folders && files && path);
    QTRY_COMPARE_WITH_TIMEOUT(path->text(), QString("/home/quesail"), 6000);
    QVERIFY(files->topLevelItemCount() > 0);
    auto samples = folders->findItems("samples", Qt::MatchExactly | Qt::MatchRecursive);
    if (!samples.isEmpty()) {
        folders->setCurrentItem(samples.first());
        QTRY_COMPARE_WITH_TIMEOUT(path->text(), QString("/home/quesail/samples"), 6000);
        QVERIFY(!files->findItems("example.txt", Qt::MatchExactly).isEmpty());
    } else {
        folders->setCurrentItem(folders->topLevelItem(0));
        QTRY_COMPARE_WITH_TIMEOUT(path->text(), QString("/"), 6000);
    }
    if (!qEnvironmentVariableIsEmpty("QUESAIL_SSH_FILES_SCREENSHOT")) {
        QTemporaryDir local;
        QVERIFY(local.isValid());
        QFile example(local.filePath("local-notes.txt"));
        QVERIFY(example.open(QIODevice::WriteOnly));
        QCOMPARE(example.write("notes\n"), qint64(6));
        example.close();
        auto *localPath = pane->findChild<QLineEdit*>("sftpLocalPath");
        localPath->setText(local.path());
        QTest::keyClick(localPath, Qt::Key_Return);
        QTest::qWait(100);
        QVERIFY(pane->grab().save(qEnvironmentVariable("QUESAIL_SSH_FILES_SCREENSHOT")));
    }
    auto* disconnect = pane->findChild<QToolButton*>("sshDisconnect");
    QVERIFY(disconnect && disconnect->isEnabled());
    disconnect->click();
    QVERIFY(!navigation->connectionOpen(profile.id));
    QVERIFY(path->text().isEmpty());
    QCOMPARE(folders->topLevelItemCount(), 0);
}

void UiTest::sshTerminalAlternateScreenAndSearch() {
    SshTerminal terminal(nullptr);
    terminal.resize(800, 450);
    terminal.show();
    terminal.output("Error 123\r\nerror abc\r\n");
    terminal.setSearch("error [0-9]+", true, false);
    QCOMPARE(terminal.findNext(), 1);
    QCOMPARE(terminal.textCursor().selectedText(), QString("Error 123"));
    terminal.setSearch({}, false, false);
    terminal.output("\x1b[?1049h\x1b[2J\x1b[2;5H\x1b[38;2;11;22;33m");
    terminal.output(QStringLiteral("终端 e\u0301").toUtf8());
    QVERIFY(!terminal.toPlainText().contains("Error 123"));
    QCOMPARE(terminal.document()->find("终端").charFormat().foreground().color(), QColor(11,22,33));
    terminal.output("\x1b[?1049l");
    QVERIFY(terminal.toPlainText().contains("Error 123"));
    QVERIFY(!terminal.toPlainText().contains("终端"));
    QByteArray input;
    terminal.setSender([&](QByteArray bytes) { input += bytes; });
    terminal.output("\x1b[?1000h\x1b[?1006h");
    QTest::mouseClick(terminal.viewport(), Qt::LeftButton, Qt::NoModifier, QPoint(12,10));
    QVERIFY(input.contains("\x1b[<0;"));
}

void UiTest::sshConfigImportPreviewsAndKeepsJumpReferences() {
    using namespace quesail;
    QTemporaryDir workspace;
    QVERIFY(workspace.isValid());
    QFile config(workspace.filePath("config"));
    QVERIFY(config.open(QIODevice::WriteOnly));
    config.write("Host edge\n  HostName edge.invalid\n  Port 2222\n  User ops\n"
                 "Host inside\n  HostName inside.invalid\n  User dev\n  ProxyJump edge\n"
                 "Host command-only\n  ProxyCommand echo unused\n"
                 "Host *\n  User fallback\n");
    config.close();
    MainWindow window(withSqliteFixture(workspace.path()));
    window.show();
    auto *action = window.findChild<QAction*>("importOpenSshConfig");
    QVERIFY(action);
    bool reviewed = false;
    QWidget *lastModal = nullptr;
    QElapsedTimer modalAge;
    QTimer timer;
    connect(&timer, &QTimer::timeout, &window, [&] {
        auto *modal = QApplication::activeModalWidget();
        if (modal != lastModal) {
            lastModal = modal;
            modalAge.start();
        }
        if (modal && modalAge.elapsed() > 5000) {
            modal->close();
            return;
        }
        if (auto *picker = qobject_cast<QFileDialog*>(modal)) {
            const QFileInfo selected(config.fileName());
            if (picker->directory().canonicalPath() != selected.dir().canonicalPath()) {
                picker->setDirectory(selected.absolutePath());
                return;
            }
            picker->selectFile(selected.fileName());
            if (auto *edit = picker->findChild<QLineEdit*>(QStringLiteral("fileNameEdit"));
                edit && edit->text() != selected.fileName()) {
                edit->setText(selected.fileName());
            }
            const auto files = picker->selectedFiles();
            if (!files.isEmpty() && QFileInfo(files.constFirst()).canonicalFilePath() == selected.canonicalFilePath())
                QMetaObject::invokeMethod(picker, "accept");
        } else if (auto *preview = qobject_cast<QDialog*>(modal);
                   preview && preview->objectName() == "openSshImportPreview") {
            const auto *list = preview->findChild<QListWidget*>();
            reviewed = list && list->count() == 3;
            if (auto *ok = preview->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok))
                ok->click();
        }
    });
    timer.start(25);
    action->trigger();
    QVERIFY(reviewed);
    const auto saved = ProfileStore(localStorePath(workspace.path())).load();
    const auto edge = std::find_if(saved.cbegin(), saved.cend(), [](const auto &p) { return p.name == "edge"; });
    const auto inside = std::find_if(saved.cbegin(), saved.cend(), [](const auto &p) { return p.name == "inside"; });
    QVERIFY(edge != saved.cend() && inside != saved.cend());
    QCOMPARE(edge->ssh.port, 2222);
    QCOMPARE(edge->ssh.user, QString("ops"));
    QCOMPARE(inside->ssh.jumpIds, QStringList{edge->id});
    QVERIFY(std::none_of(saved.cbegin(), saved.cend(), [](const auto &p) { return p.name == "command-only"; }));
}

void UiTest::sshP0RoutedWorkspace() {
    using namespace quesail;
    const int port = qEnvironmentVariableIntValue("QUESAIL_TEST_STANDALONE_SSH_PORT");
    const auto secondKey = qEnvironmentVariable("QUESAIL_TEST_SSH_SECOND_KEY");
    const auto targetKey = qEnvironmentVariable("QUESAIL_TEST_SSH_TARGET_KEY");
    if (!port || secondKey.isEmpty() || targetKey.isEmpty() || !sshAvailable())
        QSKIP("需要隔离的两级 OpenSSH 跳板环境");
    QTemporaryDir workspace, upload, download;
    QVERIFY(workspace.isValid() && upload.isValid() && download.isValid());
    ConnectionProfile first;
    first.id = "ssh-p0-first";
    first.name = "边缘跳板";
    first.driver = DatabaseKind::Ssh;
    first.host = first.ssh.host = "127.0.0.1";
    first.port = first.ssh.port = port;
    first.user = first.ssh.user = "quesail";
    first.ssh.enabled = true;
    first.ssh.hostKey = qEnvironmentVariable("QUESAIL_TEST_STANDALONE_SSH_HOST_KEY");
    first.ssh.authentication = SshAuthentication::PublicKey;
    first.ssh.keyFile = qEnvironmentVariable("QUESAIL_TEST_STANDALONE_SSH_PRIVATE_KEY");
    auto second = first;
    second.id = "ssh-p0-second";
    second.name = "内网跳板";
    second.host = second.ssh.host = "second";
    second.port = second.ssh.port = 2222;
    second.ssh.hostKey = secondKey;
    auto target = second;
    target.id = "ssh-p0-target";
    target.name = "隔离区服务器";
    target.groupId = "prod-env";
    target.host = target.ssh.host = "target";
    target.ssh.hostKey = targetKey;
    target.ssh.jumpIds = QStringList{first.id, second.id};
    ProfileStore(localStorePath(workspace.path())).saveWorkspace({{first, second, target}, {{"prod-env", "生产环境"}}});
    MainWindow window(withSqliteFixture(workspace.path()));
    window.resize(1420, 880);
    window.show();
    auto *pickerAction = window.findChild<QAction*>("quickSshConnection");
    QVERIFY(pickerAction);
    auto choose = [&](const QString &host) {
        QTimer::singleShot(0, &window, [&, host] {
            auto *picker = window.findChild<QDialog*>("sshHostPicker");
            if (!picker) return;
            auto *search = picker->findChild<QLineEdit*>("sshHostSearch");
            search->setText(host);
            QTest::keyClick(search, Qt::Key_Return);
        });
    };
    choose("target 生产");
    pickerAction->trigger();
    auto *workspaces = window.findChild<QTabWidget*>("queryTabs");
    auto *pane = dynamic_cast<SshPane*>(workspaces->currentWidget());
    QVERIFY(pane);
    QTRY_VERIFY_WITH_TIMEOUT(pane->connected(), 10000);
    QVERIFY(workspaces->tabText(workspaces->currentIndex()).contains("生产"));
    auto *route = pane->findChild<QLabel*>("sshRoute");
    QVERIFY(route->text().contains("quesail@second") && route->text().contains("quesail@target"));
    auto *term = pane->findChild<QPlainTextEdit*>("sshTerminal");
    auto send = [](QPlainTextEdit *terminal, const char *command) {
        QTest::keyClicks(terminal, command);
        QTest::keyClick(terminal, Qt::Key_Return);
    };
    QTRY_VERIFY_WITH_TIMEOUT(term->toPlainText().contains("$"), 6000);
    send(term, "vim -Nu NONE -i NONE -n samples/example.txt");
    QTRY_VERIFY_WITH_TIMEOUT(term->toPlainText().contains("fixture-file"), 6000);
    QTest::keyClick(term, Qt::Key_Escape);
    send(term, ":q!");
    QTRY_VERIFY_WITH_TIMEOUT(!term->toPlainText().contains("fixture-file"), 6000);
    send(term, "htop");
    QTRY_VERIFY_WITH_TIMEOUT(term->toPlainText().contains("Tasks:"), 6000);
    QTest::keyClick(term, Qt::Key_F10);
    QTRY_VERIFY_WITH_TIMEOUT(!term->toPlainText().contains("Tasks:"), 6000);
    send(term, "tmux new-session 'echo quesail-split; read x'");
    QTRY_VERIFY_WITH_TIMEOUT(term->toPlainText().contains("[0]"), 6000);
    QTest::keyClick(term, Qt::Key_Return);
    QTRY_VERIFY_WITH_TIMEOUT(term->toPlainText().contains("exited"), 6000);
    auto *split = pane->findChild<QToolButton*>("sshSplit");
    QVERIFY(split);
    QTimer::singleShot(0, &window, [&] {
        auto *menu = pane->findChild<QMenu*>();
        if (!menu || menu->actions().isEmpty()) return;
        choose("边缘跳板");
        auto *action = menu->actions().first();
        menu->close();
        action->trigger();
    });
    split->click();
    QCOMPARE(pane->sessions().size(), 2);
    auto *secondPane = pane->sessions().last();
    QTRY_VERIFY_WITH_TIMEOUT(secondPane->connected(), 10000);
    secondPane->closeSplit();
    QCOMPARE(pane->sessions().size(), 1);
    QVERIFY(pane->connected());

    auto *tabs = pane->findChild<QTabWidget*>("sshWorkspaceTabs");
    tabs->setCurrentIndex(1);
    auto *remotePath = pane->findChild<QLineEdit*>("sftpPath");
    auto *localPath = pane->findChild<QLineEdit*>("sftpLocalPath");
    auto *files = pane->findChild<QTreeWidget*>("sftpFiles");
    QVERIFY(remotePath && localPath && files);
    QTRY_COMPARE_WITH_TIMEOUT(remotePath->text(), QString("/home/quesail"), 6000);
    pane->findChild<QCheckBox *>("sftpFollowTerminal")->setChecked(true);
    auto *emulator = static_cast<SshTerminal *>(term);
    emulator->output("\x1b]7;file://unrelated.test/tmp\a");
    QCOMPARE(remotePath->text(), QString("/home/quesail"));
    tabs->setCurrentIndex(0);
    emulator->output("\x1b]7;file:///home/quesail/samples\a");
    QCOMPARE(remotePath->text(), QString("/home/quesail"));
    tabs->setCurrentIndex(1);
    QTRY_COMPARE_WITH_TIMEOUT(remotePath->text(), QString("/home/quesail/samples"), 6000);
    emulator->output("\x1b]7;file:///home/quesail\a");
    QTRY_COMPARE_WITH_TIMEOUT(remotePath->text(), QString("/home/quesail"), 6000);
    const auto filename = QUuid::createUuid().toString(QUuid::Id128) + ".txt";
    QFile source(upload.filePath(filename));
    QVERIFY(source.open(QIODevice::WriteOnly));
    QCOMPARE(source.write("ssh-p0-dual-pane\n"), qint64(17));
    source.close();
    auto confirm = [&] {
        QTimer::singleShot(0, &window, [&] {
            if (auto *dialog = qobject_cast<quesail::ui::MessageDialog*>(QApplication::activeModalWidget()))
                dialog->button(QMessageBox::Ok)->click();
            else if (auto *dialog = qobject_cast<QMessageBox*>(QApplication::activeModalWidget()))
                dialog->button(QMessageBox::Ok)->click();
        });
    };
    QMimeData mime;
    mime.setUrls({QUrl::fromLocalFile(source.fileName())});
    QDragEnterEvent enter(QPoint(5,5), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(files->viewport(), &enter);
    QVERIFY(enter.isAccepted());
    confirm();
    QDropEvent drop(QPointF(files->viewport()->width()/2, files->viewport()->height()-4), Qt::CopyAction,
                    &mime, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(files->viewport(), &drop);
    QTRY_VERIFY_WITH_TIMEOUT(!files->findItems(filename, Qt::MatchExactly).isEmpty(), 10000);
    localPath->setText(download.path());
    QTest::keyClick(localPath, Qt::Key_Return);
    files->setCurrentItem(files->findItems(filename, Qt::MatchExactly).first());
    confirm();
    pane->findChild<QToolButton*>("sftpDownload")->click();
    QFile downloaded(download.filePath(filename));
    QTRY_VERIFY_WITH_TIMEOUT(downloaded.exists(), 10000);
    QVERIFY(downloaded.open(QIODevice::ReadOnly));
    QCOMPARE(downloaded.readAll(), QByteArray("ssh-p0-dual-pane\n"));
}

void UiTest::packagedDatabaseArtwork() {
    using K = quesail::DatabaseKind;
    QCOMPARE(QDir(":/database-icons").entryList({"*.png"}, QDir::Files).size(),225);
    QVERIFY(QFile::exists(":/database-icons/LICENSE"));
    const auto verify = [](K kind,const QString &resource) {
        const auto expected = QIcon(resource).pixmap(48,48).toImage();
        QVERIFY(!expected.isNull());
        QCOMPARE(quesail::ui::databaseIcon(kind).pixmap(48,48).toImage(),expected);
    };
    verify(K::MySQL,":/database-icons/mysql.png");
    verify(K::Ssh,":/database-icons/ssh.png");
    verify(K::GBase8c,":/database-icons/gbase.png");
    verify(K::NebulaGraph,":/database-icons/nebula.png");
    verify(K::DynamoDb,":/database-icons/dynamodb.png");
    verify(K::Mqtt,":/database-icons/mqtt.png");
    verify(K::YugabyteDb,":/database-icons/yugabytedb.png");
    for (const auto kind : {K::Valkey,K::OpenSearch,K::Nats,K::Couchbase,K::Firestore,K::DocumentDb,
                            K::CosmosDb,K::RavenDb,K::ScyllaDb,K::TimescaleDb,K::RisingWave,K::Materialize,
                            K::Artemis,K::Sqs,K::ServiceBus,K::PubSub,
                            K::MogDb,K::SingleStore,K::Hologres,K::AliyunOss,K::TencentCos,
                            K::AmazonS3,K::QiniuKodo,K::Kubernetes,K::Telnet,K::SerialPort,
                            K::TcpSocket,K::Ldap})
        verify(kind, ":/database-icons/" + quesail::databaseKindKey(kind) + ".png");
    const auto opaqueArea = [](const QIcon& icon) {
        const auto image = icon.pixmap(16, 16).toImage();
        int area = 0;
        for (int y = 0; y < image.height(); ++y)
            for (int x = 0; x < image.width(); ++x)
                area += qAlpha(image.pixel(x, y));
        return area;
    };
    QVERIFY(opaqueArea(quesail::ui::connectionListIcon(K::MySQL)) >
            opaqueArea(quesail::ui::databaseIcon(K::MySQL)));
}

void UiTest::querySnippetsSaveGroupOpenArchiveAndRestoreWithoutConnecting() {
    using namespace quesail;
    QTemporaryDir directory;
    const auto path = localStorePath(directory.path());
    ConnectionProfile profile; profile.id="snippet-ui";profile.name="片段测试";
    profile.driver=DatabaseKind::MySQL; profile.host="127.0.0.1";profile.port=9;profile.database="demo";
    ProfileStore(path).save({profile});
    ApplicationSettings settings;
    settings.autoMetadata = false;
    settings.formatting.keywordCase = sql::compiler::KeywordCase::Lower;
    saveApplicationSettings(path, settings);
    MetadataSnapshot snapshot;
    snapshot.profileId = profile.id;
    snapshot.identity = metadataIdentity(profile);
    snapshot.database = profile.database;
    snapshot.driver = profile.driver;
    snapshot.key = metadataKey(profile, profile.database, {});
    snapshot.refreshedMs = QDateTime::currentMSecsSinceEpoch();
    for (const auto &[name, kind] : {std::pair{"available_accounts", "table"},
                                    std::pair{"available_users", "view"}}) {
        MetadataObject object;
        object.key = object.name = QString::fromLatin1(name);
        object.kind = QString::fromLatin1(kind);
        object.database = profile.database;
        snapshot.objects.append(object);
    }
    { MetadataStore cache(path); cache.replace(snapshot); }
    updateQuerySnippets(path,[](auto &l){
        l.groups={{"g3","snippet-ui","demo","g2","活跃用户"},{"g1","snippet-ui","demo",{},"业务分析"},{"g2","snippet-ui","demo","g1","用户"}};
        l.snippets << QuerySnippet{"filter","snippet-ui","demo","g3","active_filter","仅保留活跃用户","WHERE active = {{active}}",false};
        l.snippets << QuerySnippet{"archived","snippet-ui","demo",{},"old_filter",{},"WHERE active=0",true};
    });
    QJsonObject tab{{"kind","query"},{"profileId",profile.id},{"database","demo"},{"sql","SELECT * FROM users;"},{"title","片段查询"}};
    LocalStore(path).putDocument("workspace-session",QJsonDocument(QJsonObject{{"version",3},{"queries",QJsonArray{tab}},{"active",0}}).toJson());
    MainWindow window(withSqliteFixture(directory.path()));window.show();window.activateWindow();
    auto *controller=window.findChild<QuerySnippetController*>();
    auto *navigation=window.findChild<NavigationPane*>("navigationPane");
    auto *service=window.findChild<QueryService*>();
    auto *tabs=window.findChild<QTabWidget*>("queryTabs");
    QVERIFY(controller && navigation && service && tabs);
    auto *pane=qobject_cast<QueryPane*>(tabs->currentWidget());QVERIFY(pane);
    QCOMPARE(pane->profileId,profile.id);QCOMPARE(pane->database,QString("demo"));
    // Inject owned catalog fixtures; no MySQL server or user's connection is contacted.
    auto *connection=navigation->connectionItem(profile.id);QVERIFY(connection);
    CatalogNode db;db.kind="database";db.name=db.database="demo";
    auto *database=new QTreeWidgetItem(connection,{db.name});
    database->setData(0,Qt::UserRole,profile.id);database->setData(0,Qt::UserRole+2,QVariant::fromValue(db));
    database->setData(0,Qt::UserRole+3,true);connection->setData(0,Qt::UserRole+3,true);
    auto *tables = new QTreeWidgetItem(database, {"表"});
    auto *views = new QTreeWidgetItem(database, {"视图"});
    navigation->setSnippetLibrary(loadQuerySnippets(path));
    auto find=[&](const QString &kind,const QString &key=QString{}){
        return navigation->findCatalogItem(profile.id,[&](const auto &n){return n.kind==kind && (key.isEmpty() || n.key==key);});
    };
    auto *folder=find("querySnippets");QVERIFY(folder);QCOMPARE(folder->text(0),QString("查询库"));
    QCOMPARE(database->child(0), tables);
    QCOMPARE(database->child(1), views);
    QCOMPARE(database->child(database->childCount() - 1), folder);
    QVERIFY(find("snippetGroup","g3"));QVERIFY(find("querySnippet","filter"));
    QVERIFY(!find("querySnippet","archived"));
    QVERIFY(!find("querySnippet","filter")->data(0,Qt::UserRole+2).value<CatalogNode>().expandable);
    const auto before=tabs->count();
    emit navigation->snippetRequested("filter");
    QCOMPARE(tabs->count(),before+1);
    pane=qobject_cast<QueryPane*>(tabs->currentWidget());QVERIFY(pane);
    QCOMPARE(pane->editor->toPlainText(),QString("WHERE active = {{active}}"));
    const QString selectedSql = "JOIN teams t ON t.id = u.team_id";
    pane->editor->setPlainText("SELECT * FROM users u\n" + selectedSql);
    auto cursor = pane->editor->textCursor();
    cursor.movePosition(QTextCursor::End);
    cursor.movePosition(QTextCursor::StartOfBlock, QTextCursor::KeepAnchor);
    pane->editor->setTextCursor(cursor);
    emit pane->editor->saveSnippetRequested();
    auto *snippet = qobject_cast<QuerySnippetPane *>(tabs->currentWidget());
    QVERIFY(snippet);
    QVERIFY(!QApplication::activeModalWidget());
    QCOMPARE(snippet->draft().sql, selectedSql);
    QCOMPARE(pane->editor->selectedSqlOrAll(), selectedSql);
    auto *name = snippet->findChild<QLineEdit *>("snippetName");
    auto *groups = snippet->findChild<QComboBox *>("snippetGroup");
    auto *save = snippet->findChild<QPushButton *>("saveSnippetPane");
    auto *feedback = snippet->findChild<QLabel *>("snippetSaveError");
    QVERIFY(name && groups && save && feedback);
    groups->showPopup();
    auto *groupTree = groups->findChild<QTreeView *>("contextPickerTree");
    auto *groupSearch = groups->findChild<QLineEdit *>("contextPickerSearch");
    QVERIFY(groupTree && groupTree->isVisible() && groupSearch);
    auto *model = groupTree->model();
    QCOMPARE(model->rowCount(), 2);
    const auto root = model->index(1, 0);
    const auto child = model->index(0, 0, root);
    const auto leaf = model->index(0, 0, child);
    QCOMPARE(root.data().toString(), QString("业务分析"));
    QCOMPARE(child.data().toString(), QString("用户"));
    QCOMPARE(leaf.data().toString(), QString("活跃用户"));
    groupTree->setCurrentIndex(leaf);
    groupTree->scrollTo(leaf, QAbstractItemView::EnsureVisible);
    const auto picker = groupTree->viewport()->grab();
    const auto indentPoint = QPoint(3, groupTree->visualRect(leaf).center().y());
    const auto pixel = indentPoint * picker.devicePixelRatio();
    QCOMPARE(picker.toImage().pixelColor(pixel), QColor(Qt::white));
    const auto pickerPreview = qEnvironmentVariable("QUESAIL_DIALOG_PREVIEW_DIR");
    if (!pickerPreview.isEmpty())
        QVERIFY(groupTree->window()->grab().save(QDir(pickerPreview).filePath("group-picker.png")));
    groupTree->collapse(root);
    QVERIFY(!groupTree->isExpanded(root));
    groupSearch->setText("活跃");
    QCOMPARE(model->rowCount(), 1);
    QCOMPARE(groupTree->currentIndex().data().toString(), QString("活跃用户"));
    QVERIFY(groupTree->isExpanded(groupTree->currentIndex().parent()));
    QTest::keyClick(groupSearch, Qt::Key_Return);
    QCOMPARE(groups->currentData().toString(), QString("g3"));
    QVERIFY(!groupTree->isVisible());
    name->setText("active_filter");
    save->click();
    QVERIFY(feedback->text().contains("唯一"));
    QCOMPARE(tabs->currentWidget(), snippet);
    name->setText("team_join");
    auto *newGroup = snippet->findChild<QToolButton *>("newSnippetPaneGroup");
    QVERIFY(newGroup && !newGroup->icon().isNull());
    bool choseParent = false;
    QTimer::singleShot(0, &window, [&] {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!dialog) return;
        auto *input = dialog->findChild<QLineEdit *>("newSnippetGroupName");
        auto *parents = dialog->findChild<QComboBox *>("newSnippetGroupParent");
        auto *buttons = dialog->findChild<QDialogButtonBox *>();
        if (!input || !parents || !buttons) {
            dialog->reject();
            return;
        }
        choseParent = parents->findData("g2") >= 0 && parents->findData("g3") < 0;
        parents->setCurrentIndex(parents->findData("g2"));
        input->setText("团队查询");
        buttons->button(QDialogButtonBox::Ok)->click();
        if (dialog->isVisible()) dialog->reject();
    });
    newGroup->click();
    QVERIFY(choseParent);
    const auto teamGroup = groups->currentData().toString();
    QCOMPARE(groups->currentText(), QString("业务分析 / 用户 / 团队查询"));
    QVERIFY(find("snippetGroup", teamGroup));
    QCOMPARE(snippet->draft().sql, selectedSql);
    save->click();
    QVERIFY(!snippet->dirty());
    QCOMPARE(tabs->tabText(tabs->indexOf(snippet)), QString("team_join · 查询片段"));
    tabs->setCurrentWidget(pane);
    auto library=loadQuerySnippets(path);QCOMPARE(library.snippets.size(),3);
    const auto created=std::find_if(library.snippets.cbegin(),library.snippets.cend(),[](const auto &s){return s.name=="team_join";});
    QVERIFY(created!=library.snippets.cend());QCOMPARE(created->groupId,teamGroup);
    QCOMPARE(created->sql, selectedSql);
    CatalogNode createdNode;
    createdNode.kind = "querySnippet";
    createdNode.database = "demo";
    createdNode.key = created->id;
    QMenu editMenu;
    controller->populate(editMenu, NodeAction::EditSnippet, profile.id, createdNode);
    const int tabCount = tabs->count();
    editMenu.actions().front()->trigger();
    QCOMPARE(tabs->count(), tabCount);
    QCOMPARE(tabs->currentWidget(), snippet);
    QVERIFY(name->isReadOnly());
    QVERIFY(!QApplication::activeModalWidget());
    tabs->setCurrentWidget(pane);
    pane->editor->setFocus();pane->editor->setPlainText("{{snippet: active");pane->editor->moveCursor(QTextCursor::End);
    auto *completion=pane->editor->findChild<SqlCompletionController*>();QSignalSpy ready(completion,&SqlCompletionController::ready);
    completion->request(SqlCompletionController::Activation::Manual);
    QTRY_VERIFY(!ready.isEmpty());
    auto result=qvariant_cast<EditorCompletionResult>(ready.last().at(0));
    QCOMPARE(result.items.size(),1);QCOMPARE(result.items[0].label,QString("active_filter"));
    CatalogNode node;node.kind="querySnippet";node.key="filter";node.name="active_filter";node.database="demo";
    QMenu archiveMenu;controller->populate(archiveMenu,NodeAction::ArchiveSnippet,profile.id,node);archiveMenu.actions().first()->trigger();
    QVERIFY(!find("querySnippet","filter"));
    ready.clear();completion->request(SqlCompletionController::Activation::Manual);QTRY_VERIFY(!ready.isEmpty());
    QVERIFY(qvariant_cast<EditorCompletionResult>(ready.last().at(0)).items.isEmpty());
    QVERIFY(controller->expand(profile.id,"demo","{{snippet: active_filter}}").contains("WHERE active"));
    QTimer::singleShot(30,&window,[&]{
        auto *dialog=window.findChild<QDialog*>("archivedSnippetsDialog");if(!dialog)return;
        auto *list=dialog->findChild<QListWidget*>();
        for(int i=0;i<list->count();++i)if(list->item(i)->data(Qt::UserRole).toString()=="filter")list->setCurrentRow(i);
        dialog->findChild<QToolButton*>("restoreSnippet")->click();dialog->accept();
    });
    QMenu restoreMenu;controller->populate(restoreMenu,NodeAction::ArchivedSnippets,profile.id,node);restoreMenu.actions().first()->trigger();
    QVERIFY(find("querySnippet","filter"));
    QCOMPARE(service->sessionCount(),0);
    connection->setExpanded(true);database->setExpanded(true);find("querySnippets")->setExpanded(true);
    for(const auto &id:{"g1","g2","g3"})find("snippetGroup",id)->setExpanded(true);
    pane->editor->setPlainText("SELECT u.id, u.name\nFROM users u\n{{snippet: team_join}}\n{{snippet: active_filter}};");
    if(const auto screenshot=qEnvironmentVariable("QUESAIL_SNIPPET_SCREENSHOT");!screenshot.isEmpty())window.grab().save(screenshot);

    const auto group = find("snippetGroup", "g3")->data(0, Qt::UserRole + 2).value<CatalogNode>();
    QMenu createMenu;
    controller->populate(createMenu, NodeAction::NewSnippet, profile.id, group);
    createMenu.actions().front()->trigger();
    auto *draft = qobject_cast<QuerySnippetPane *>(tabs->currentWidget());
    QVERIFY(draft && draft != snippet);
    QVERIFY(!QApplication::activeModalWidget());
    QCOMPARE(draft->draft().groupId, QString("g3"));
    QVERIFY(draft->draft().sql.isEmpty());
    draft->findChild<QLineEdit *>("snippetName")->setText("unfinished_filter");
    auto *draftEditor = draft->findChild<SqlEditor *>("snippetSql");
    QVERIFY(draftEditor);
    window.activateWindow();
    draftEditor->setFocus();
    QTRY_VERIFY(draftEditor->hasFocus());
    auto *draftCompletion = draftEditor->findChild<SqlCompletionController *>();
    QVERIFY(draftCompletion);
    QSignalSpy draftReady(draftCompletion, &SqlCompletionController::ready);
    draftEditor->setPlainText("select * FROM ");
    draftEditor->moveCursor(QTextCursor::End);
    QTest::keyClicks(draftEditor, "ava");
    QTRY_VERIFY(!draftReady.isEmpty());
    QStringList draftCandidates;
    for (const auto &item : qvariant_cast<EditorCompletionResult>(draftReady.last().at(0)).items)
        draftCandidates << item.label;
    QCOMPARE(draftCandidates, QStringList({"available_accounts", "available_users"}));
    QTRY_VERIFY(draftEditor->findChild<QTreeView *>("sqlCompletionPopup")->isVisible());
    QTest::keyClick(draftEditor, Qt::Key_Tab);
    QCOMPARE(draftEditor->toPlainText(), QString("select * FROM available_accounts"));
    draftReady.clear();
    draftEditor->setPlainText("{{snippet: active");
    draftEditor->moveCursor(QTextCursor::End);
    draftEditor->showCompletion();
    QTRY_VERIFY(!draftReady.isEmpty());
    const auto references = qvariant_cast<EditorCompletionResult>(draftReady.last().at(0)).items;
    QCOMPARE(references.size(), 1);
    QCOMPARE(references.front().label, QString("active_filter"));
    QTest::keyClick(draftEditor, Qt::Key_Escape);

    // Milestone 7B: SQL Signature Help popup (active param, Alt+Down overload switch, Esc dismiss).
    draftEditor->setPlainText("SELECT ROUND(1.5, ");
    draftEditor->moveCursor(QTextCursor::End);
    draftEditor->showSignatureHelp();
    QTRY_VERIFY(draftEditor->signatureHelpVisible());
    QCOMPARE(draftEditor->signatureActiveParameter(), 1);
    QVERIFY(draftEditor->signaturePopupText().contains("ROUND("));
    QCOMPARE(draftEditor->signatureActiveOverload(), 0);
    QTest::keyClick(draftEditor, Qt::Key_Down, Qt::AltModifier);
    QCOMPARE(draftEditor->signatureActiveOverload(), 1);
    QTest::keyClick(draftEditor, Qt::Key_Escape);
    QVERIFY(!draftEditor->signatureHelpVisible());

    // Milestone 7C: CTE F12 definition jump + Quick-Fix atomic apply & single undo.
    draftEditor->setPlainText("WITH active AS (SELECT id FROM available_accounts)\nSELECT id FROM active;");
    auto cteCur = draftEditor->textCursor();
    cteCur.setPosition(draftEditor->toPlainText().lastIndexOf("active") + 1);
    draftEditor->setTextCursor(cteCur);
    QVERIFY(draftEditor->triggerDefinitionJump());
    QCOMPARE(draftEditor->textCursor().position(), draftEditor->toPlainText().indexOf("active"));

    const QString starSql = "WITH src AS (SELECT 1 AS a, 2 AS b) SELECT * FROM src";
    draftEditor->setPlainText(starSql);
    auto starCur = draftEditor->textCursor();
    starCur.setPosition(starSql.indexOf('*'));
    draftEditor->setTextCursor(starCur);
    const auto qfList = draftEditor->quickFixesAtCursor();
    QVERIFY(!qfList.isEmpty());
    QVERIFY(draftEditor->applyQuickFix(qfList.front()));
    QCOMPARE(draftEditor->toPlainText(), QString("WITH src AS (SELECT 1 AS a, 2 AS b) SELECT a, b FROM src"));
    draftEditor->undo();
    QCOMPARE(draftEditor->toPlainText(), starSql);

    // Milestone 8: Optimizer static SQL lint engine + RexSimplify Quick-Fix + toggle.
    {
        draftEditor->setStaticLintEnabled(true);
        QVERIFY(draftEditor->staticLintEnabled());
        const auto lintCancel = std::make_shared<std::atomic_bool>(false);
        const auto warnCheck = checkEditorSql(
            "DELETE FROM available_accounts", draftEditor->databaseKind(), {}, {}, lintCancel,
            nullptr, false, draftEditor->serverVersions(), {}, true);
        const bool hasDmlWarn = std::any_of(warnCheck.diagnostics.cbegin(), warnCheck.diagnostics.cend(),
            [](const SqlEditorDiagnostic &d) {
                return d.ruleId == QLatin1String("lint.dml_without_where") &&
                       d.severity == quesail::sql::compiler::DiagnosticSeverity::Warning &&
                       d.warning && !d.error;
            });
        QVERIFY(hasDmlWarn);
        const auto suppressed = checkEditorSql(
            "DELETE FROM available_accounts", draftEditor->databaseKind(), {}, {}, lintCancel,
            nullptr, false, draftEditor->serverVersions(), {}, false);
        const bool anyLint = std::any_of(suppressed.diagnostics.cbegin(), suppressed.diagnostics.cend(),
            [](const SqlEditorDiagnostic &d) { return d.ruleId.startsWith(QLatin1String("lint.")); });
        QVERIFY(!anyLint);

        const QString nullSql = "SELECT id FROM available_accounts WHERE id = NULL";
        draftEditor->setPlainText(nullSql);
        auto nullCur = draftEditor->textCursor();
        nullCur.setPosition(nullSql.indexOf("= NULL") + 2);
        draftEditor->setTextCursor(nullCur);
        const auto nullFixes = draftEditor->quickFixesAtCursor();
        const auto nullFixIt = std::find_if(nullFixes.cbegin(), nullFixes.cend(), [](const SqlQuickFix &f) {
            return f.id == QLatin1String("fix.null_comparison");
        });
        QVERIFY(nullFixIt != nullFixes.cend());
        QVERIFY(draftEditor->applyQuickFix(*nullFixIt));
        QCOMPARE(draftEditor->toPlainText(), QString("SELECT id FROM available_accounts WHERE id IS NULL"));
        draftEditor->undo();
        QCOMPARE(draftEditor->toPlainText(), nullSql);

        draftEditor->setStaticLintEnabled(false);
        QVERIFY(!draftEditor->staticLintEnabled());
        draftEditor->setStaticLintEnabled(true);
    }

    const QString unformatted = "select id from available_accounts where id=1;";
    const auto querySql = pane->editor->toPlainText();
    draftEditor->setPlainText(unformatted);
    auto *format = draft->findChild<QToolButton *>("formatSnippetSql");
    QVERIFY(format && !format->icon().isNull());
    format->click();
    QTRY_VERIFY(draftEditor->toPlainText().contains('\n'));
    QVERIFY(draftEditor->toPlainText().startsWith("select "));
    QCOMPARE(pane->editor->toPlainText(), querySql);
    draftEditor->undo();
    QCOMPARE(draftEditor->toPlainText(), unformatted);
    auto *convert = draft->findChild<QToolButton *>("convertSnippetSql");
    QVERIFY(convert);
    bool openedConverter = false;
    QTimer::singleShot(30, &window, [&] {
        if (auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget())) {
            auto *source = dialog->findChild<SqlEditor *>("conversionSource");
            openedConverter = source && source->toPlainText() == unformatted;
            dialog->reject();
        }
    });
    convert->click();
    QVERIFY(openedConverter);
    QCOMPARE(service->sessionCount(), 0);
    auto *outline = draft->findChild<QToolButton *>("toggleSnippetOutline");
    auto *outlineTree = draft->findChild<QTreeWidget *>("sqlOutlineTree");
    QVERIFY(outline && outlineTree && outline->isChecked() && !outline->icon().isNull());
    draftEditor->setPlainText("-- 示例 CTE\nWITH active AS (SELECT 1 AS id)\nSELECT id FROM active;");
    QTRY_VERIFY_WITH_TIMEOUT(outlineTree->isEnabled() && outlineTree->topLevelItemCount() == 1, 4500);
    outlineTree->expandAll();
    QTreeWidgetItemIterator outlineNode(outlineTree);
    while (*outlineNode && !(*outlineNode)->text(0).contains("active", Qt::CaseInsensitive)) ++outlineNode;
    QVERIFY(*outlineNode);
    QMetaObject::invokeMethod(outlineTree, "itemActivated", Qt::DirectConnection,
                              Q_ARG(QTreeWidgetItem *, *outlineNode), Q_ARG(int, 0));
    QVERIFY(draftEditor->textCursor().selectedText().contains("active"));
    QVERIFY(draft->dirty());
    if (const auto screenshot = qEnvironmentVariable("QUESAIL_SNIPPET_PANE_SCREENSHOT"); !screenshot.isEmpty())
        QVERIFY(window.grab().save(screenshot));
    outline->click();
    QVERIFY(!outlineTree->isVisible());
    draftEditor->setPlainText("WHERE active = 1");
    QVERIFY(window.close());
    MainWindow restored(withSqliteFixture(directory.path()));
    auto *restoredTabs = restored.findChild<QTabWidget *>("queryTabs");
    auto *restoredDraft = qobject_cast<QuerySnippetPane *>(restoredTabs->currentWidget());
    QVERIFY(restoredDraft && restoredDraft->dirty());
    QCOMPARE(restoredDraft->draft().name, QString("unfinished_filter"));
    QCOMPARE(restoredDraft->draft().sql, QString("WHERE active = 1"));
    QCOMPARE(restoredDraft->draft().groupId, QString("g3"));
    QVERIFY(!restoredDraft->findChild<QToolButton *>("toggleSnippetOutline")->isChecked());
}

void UiTest::connectionFormLayoutPreservesFieldsAndMasksPasswords() {
    using namespace quesail;
    ConnectionProfile profile;
    profile.name = "本地开发库";
    profile.driver = DatabaseKind::MySQL;
    profile.host = "127.0.0.1";
    profile.port = 3306;
    profile.user = "dev";
    profile.database = "workbench_dev";
    profile.advanced.connectTimeout = 10;
    profile.advanced.readTimeout = 30;
    profile.tls = true;
    profile.ssl.tlsVersions = "TLSv1.3,TLSv1.2";
    profile.notes = "本地开发数据。";
    QueryService service;
    ConnectionDialog dialog(profile, false, {}, service);
    dialog.show();
    auto* tabs = dialog.findChild<QTabWidget*>("connectionSettingsTabs");
    auto* host = dialog.findChild<QLineEdit*>("connectionHost");
    auto* port = dialog.findChild<QSpinBox*>("connectionPort");
    auto* password = dialog.findChild<QLineEdit*>("connectionPassword");
    QVERIFY(tabs && host && port && password);
    QCOMPARE(host->parentWidget(), port->parentWidget());
    QCOMPARE(host->accessibleName(), QString("主机"));
    QCOMPARE(port->accessibleName(), QString("端口"));
    for (int i = 0; i < tabs->count(); ++i) {
        QVERIFY(!tabs->tabIcon(i).isNull());
        QVERIFY(qobject_cast<QScrollArea*>(tabs->widget(i)));
    }

    const auto preview = qEnvironmentVariable("QUESAIL_CONNECTION_FORM_PREVIEW_DIR");
    const auto capture = [&](const char* file) {
        QCoreApplication::processEvents();
        return preview.isEmpty() || dialog.grab().save(QDir(preview).filePath(file));
    };
    QVERIFY(capture("connection-general.png"));
    auto* badge = dialog.findChild<QLabel*>("connectionBadge");
    QVERIFY(badge);
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    QVERIFY(!badge->pixmap().isNull());
#else
    QVERIFY(!badge->pixmap(Qt::ReturnByValue).isNull());
#endif
    auto* passwordless = dialog.findChild<QCheckBox*>("connectionPasswordless");
    auto* rememberPassword = dialog.findChild<QCheckBox*>("saveConnectionPassword");
    QVERIFY(passwordless && rememberPassword);
    QVERIFY(passwordless->geometry().bottom() < rememberPassword->geometry().top());
    const auto* saveButton = dialog.findChild<QPushButton*>("saveConnection");
    QVERIFY(saveButton && saveButton->isVisible());
    for (const auto* id : {"connectionBack", "manageConnectionDriver", "cancelConnection", "testConnection"}) {
        const auto* button = dialog.findChild<QPushButton*>(id);
        QVERIFY(button && button->isVisible());
        QCOMPARE(saveButton->parentWidget(), button->parentWidget());
        QCOMPARE(saveButton->geometry().top(), button->geometry().top());
        QCOMPARE(saveButton->height(), button->height());
    }

    password->setText("temporary-ui-test-value");
    QCOMPARE(password->echoMode(), QLineEdit::Password);
    QVERIFY(!password->actions().isEmpty());
    password->actions().constFirst()->trigger();
    QCOMPARE(password->echoMode(), QLineEdit::Normal);
    tabs->setCurrentIndex(1);
    QCOMPARE(password->echoMode(), QLineEdit::Password);
    auto* readEnabled = dialog.findChild<QCheckBox*>("connection_readTimeoutEnabled");
    auto* readTimeout = dialog.findChild<QSpinBox*>("connection_readTimeout");
    QVERIFY(readEnabled && readTimeout);
    QCOMPARE(readEnabled->parentWidget(), readTimeout->parentWidget());
    QCOMPARE(readTimeout->value(), 30);
    QVERIFY(capture("connection-advanced.png"));
    QVERIFY(readTimeout->geometry().left() > readEnabled->geometry().right());
    readEnabled->setChecked(false);
    QVERIFY(!readTimeout->isEnabled());
    QCOMPARE(dialog.profile().advanced.readTimeout, 0);
    auto* tlsVersions = dynamic_cast<quesail::ui::Select*>(dialog.findChild<QComboBox*>("connection_tlsVersions"));
    QVERIFY(tlsVersions);
    for (int i = 0; i < tabs->count(); ++i)
        if (tabs->tabText(i) == "SSL")
            tabs->setCurrentIndex(i);
    QVERIFY(tlsVersions->isVisible() && tlsVersions->isEnabled());
    QCOMPARE(tlsVersions->currentData().toString(), profile.ssl.tlsVersions);
    QCOMPARE(dialog.profile().ssl.tlsVersions, profile.ssl.tlsVersions);
    QVERIFY(capture("connection-ssl.png"));
    const auto tls13 = tlsVersions->findData(QString("TLSv1.3"));
    QVERIFY(tls13 >= 0);
    tlsVersions->setCurrentIndex(tls13);
    QCOMPARE(dialog.profile().ssl.tlsVersions, QString("TLSv1.3"));
    tlsVersions->setCurrentIndex(0);
    QVERIFY(dialog.profile().ssl.tlsVersions.isEmpty());
    tabs->setCurrentIndex(tabs->count() - 1);
    auto* notes = dialog.findChild<QPlainTextEdit*>("connectionNotes");
    QVERIFY(notes && notes->isVisible());
    QCOMPARE(notes->toPlainText(), profile.notes);
    QVERIFY(capture("connection-notes.png"));
    QCOMPARE(dialog.profile().database, profile.database);
    QCOMPARE(dialog.profile().host, profile.host);
    QCOMPARE(dialog.profile().password, QString("temporary-ui-test-value"));
    QCOMPARE(service.sessionCount(), 0);
}

void UiTest::driverManagerJavaLaunchSettingsPreviewValidateAndPersist() {
    using namespace quesail;
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto organization = QCoreApplication::organizationName();
    const auto format = QSettings::defaultFormat();
    const auto restore = qScopeGuard([&] {
        QCoreApplication::setOrganizationName(organization);
        QSettings::setDefaultFormat(format);
    });
    QCoreApplication::setOrganizationName("Quesail-JavaLaunch-UI-Test");
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, directory.path());
    MainWindow window(withSqliteFixture(directory.path()));
    window.show();
    window.findChild<QAction*>("menuDriverStatus")->trigger();
    auto* tabs = window.findChild<QTabWidget*>("queryTabs");
    auto* pane = tabs->currentWidget();
    pane->findChild<QListWidget*>("driverSections")->setCurrentRow(1);
    auto* configure = pane->findChild<QPushButton*>("configureJavaLaunch");
    QVERIFY(configure && configure->isVisible() && configure->isEnabled());
    bool inspected = false;
    QTimer::singleShot(0, &window, [&] {
        auto* dialog = dynamic_cast<JavaLaunchDialog*>(QApplication::activeModalWidget());
        QVERIFY(dialog);
        const auto dismiss = qScopeGuard([&] { if (dialog->isVisible()) dialog->reject(); });
        auto* initial = dialog->findChild<QSpinBox*>("javaInitialHeap");
        auto* maximum = dialog->findChild<QSpinBox*>("javaMaximumHeap");
        auto* options = dialog->findChild<QPlainTextEdit*>("javaVmOptions");
        auto* preview = dialog->findChild<QPlainTextEdit*>("javaLaunchPreview");
        auto* variables = dialog->findChild<QTableView*>("javaEnvironment");
        auto* pages = dialog->findChild<QTabWidget*>("javaLaunchTabs");
        auto* save = dialog->findChild<QPushButton*>("saveJavaLaunchSettings");
        QVERIFY(initial && maximum && options && preview && variables && pages && save);
        QCOMPARE(initial->value(), 0); QCOMPARE(maximum->value(), 384);
        QVERIFY(preview->isReadOnly()); QVERIFY(preview->toPlainText().contains("-Xmx384m"));
        initial->setValue(256); maximum->setValue(128);
        QVERIFY(!save->isEnabled());
        maximum->setValue(512); initial->setValue(64);
        options->setPlainText("-cp /tmp/replacement"); QVERIFY(!save->isEnabled());
        options->setPlainText("-Duser.timezone=Asia/Shanghai\n-Downed.marker=value with spaces");
        QVERIFY(save->isEnabled());
        QVERIFY(preview->toPlainText().contains("-Xms64m"));
        QVERIFY(preview->toPlainText().contains("-Xmx512m"));
        auto* model = qobject_cast<QStandardItemModel*>(variables->model());
        QVERIFY(model);
        auto* add = dialog->findChild<QPushButton*>("addJavaEnvironment");
        pages->setCurrentIndex(1);
        add->click();
        // Finish the just-opened editor before changing the model in this test.
        QTest::keyClick(variables, Qt::Key_Escape);
        model->setData(model->index(0,0), "QUESAIL_OWNED_UI_VALUE");
        model->setData(model->index(0,1), "configured value");
        add->click(); QTest::keyClick(variables, Qt::Key_Escape);
        model->setData(model->index(1,0), "QUESAIL_OWNED_UI_VALUE");
        QVERIFY(!save->isEnabled());
        model->setData(model->index(1,0), "JDK_JAVA_OPTIONS");
        model->setData(model->index(1,2), Qt::Checked, Qt::CheckStateRole);
        QVERIFY(save->isEnabled());
        QCOMPARE(javaLaunchSettings().maximumHeapMiB, 384); // Explicit save only.
        const auto screenshot = qEnvironmentVariable("QUESAIL_JAVA_LAUNCH_PREVIEW_DIR");
        if (!screenshot.isEmpty()) {
            QApplication::processEvents();
            QVERIFY(dialog->grab().save(QDir(screenshot).filePath("java-environment.png")));
            pages->setCurrentIndex(0); QApplication::processEvents();
            QVERIFY(dialog->grab().save(QDir(screenshot).filePath("java-memory.png")));
        }
        save->click();
        QCOMPARE(dialog->result(), int(QDialog::Accepted));
        inspected = true;
    });
    configure->click();
    QVERIFY(inspected);
    const auto saved = javaLaunchSettings();
    QCOMPARE(saved.initialHeapMiB, 64); QCOMPARE(saved.maximumHeapMiB, 512);
    QCOMPARE(saved.environment.value("QUESAIL_OWNED_UI_VALUE"), QString("configured value"));
    QVERIFY(saved.removedEnvironment.contains("JDK_JAVA_OPTIONS"));
    QVERIFY(pane->findChild<QLabel*>("javaLaunchStatus")->text().contains("512"));
    JavaLaunchDialog cancelled;
    cancelled.findChild<QPushButton*>("resetJavaLaunch")->click();
    QCOMPARE(cancelled.settings().maximumHeapMiB, 384);
    cancelled.reject();
    QCOMPARE(javaLaunchSettings().maximumHeapMiB, 512);
    JavaLaunchDialog reset;
    reset.findChild<QPushButton*>("resetJavaLaunch")->click();
    reset.accept();
    QCOMPARE(javaLaunchSettings().maximumHeapMiB, 384);
    QVERIFY(javaLaunchSettings().environment.isEmpty());
    QVERIFY(javaLaunchSettings().removedEnvironment.isEmpty());
}

void UiTest::driverManagerFiltersAndFocusesConnectionDriver() {
    using namespace quesail;
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    MainWindow window(withSqliteFixture(directory.path()));
    window.show();
    auto* tabs = window.findChild<QTabWidget*>("queryTabs");
    auto* tree = window.findChild<QTreeWidget*>("connectionTree");
    QVERIFY(tree && tabs);
    QCOMPARE(tree->mapToGlobal(QPoint{}).y(), tabs->tabBar()->mapToGlobal(QPoint{}).y());
    const auto preview = qEnvironmentVariable("QUESAIL_WORKSPACE_POLISH_PREVIEW_DIR");
    if (!preview.isEmpty()) {
        QCoreApplication::processEvents();
        QVERIFY(window.grab().save(QDir(preview).filePath("workspace-toolbar.png")));
    }
    auto* openDrivers = window.findChild<QAction*>("menuDriverStatus");
    auto* newConnection = window.findChild<QAction*>("menuNewConnection");
    QVERIFY(tabs && openDrivers && newConnection);
    auto* query = tabs->currentWidget();
    const int previousTabs = tabs->count();
    openDrivers->trigger();
    auto* pane = tabs->currentWidget();
    QCOMPARE(pane->objectName(), QString("driverManagerPane"));
    QCOMPARE(tabs->count(), previousTabs + 1);
    QVERIFY(!QApplication::activeModalWidget());
    auto* navigation = pane->findChild<QListWidget*>("driverSections");
    auto* grid = pane->findChild<QTableView*>("driverTable");
    auto* search = pane->findChild<QLineEdit*>("driverSearch");
    auto* family = pane->findChild<QComboBox*>("driverFamily");
    auto* path = pane->findChild<QLineEdit*>("driverStoragePath");
    auto* back = pane->findChild<QPushButton*>("returnToDriverConnection");
    QVERIFY(navigation && grid && search && family && path && back);
    QVERIFY(grid->columnWidth(1) > grid->fontMetrics().horizontalAdvance("RocketMQ Remoting"));
    navigation->setCurrentRow(1);
    auto* runtime = pane->findChild<QComboBox *>("javaRuntimeSource");
    auto* javaPath = pane->findChild<QLineEdit *>("javaRuntimePath");
    auto* saveRuntime = pane->findChild<QPushButton *>("saveJavaRuntime");
    QVERIFY(runtime && runtime->isVisible() && javaPath && saveRuntime && saveRuntime->isVisible());
    QCOMPARE(runtime->count(), 3);
    if (runtime->isEnabled()) {
        runtime->setCurrentText("自定义路径");
        QVERIFY(javaPath->isVisible());
        runtime->setCurrentText("系统 Java");
        QVERIFY(!javaPath->isVisible());
    }
    navigation->setCurrentRow(0);
    family->setCurrentText("嵌入式数据库");
    search->setText("SQLite");
    QCOMPARE(grid->model()->rowCount(), 1);
    search->setText("Oracle");
    QCOMPARE(grid->model()->rowCount(), 0);
    tabs->setCurrentWidget(query);
    openDrivers->trigger();
    QCOMPARE(tabs->currentWidget(), pane);
    QCOMPARE(tabs->count(), previousTabs + 1);
    QCOMPARE(search->text(), QString("Oracle"));

    bool suspended = false;
    QTimer::singleShot(0, &window, [&] {
        auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        if (!dialog) return;
        auto* h2 = dialog->findChild<QToolButton*>("choose_h2");
        auto* next = dialog->findChild<QPushButton*>("connectionNext");
        if (!h2 || !next) { dialog->reject(); return; }
        h2->click();
        next->click();
        auto* name = dialog->findChild<QLineEdit*>("connectionName");
        auto* manage = dialog->findChild<QPushButton*>("manageConnectionDriver");
        if (!name || !manage) { dialog->reject(); return; }
        name->setText("Unsaved H2 connection draft");
        suspended = true;
        manage->click();
    });
    newConnection->trigger();
    QVERIFY(suspended);
    QCOMPARE(tabs->currentWidget(), pane);
    QVERIFY(!QApplication::activeModalWidget());
    QVERIFY(back->isVisible());
    QVERIFY(!back->icon().isNull());
    QCOMPARE(navigation->currentRow(), 1);
    QCOMPARE(search->text(), QString("H2"));
    QVERIFY(grid->model()->rowCount() >= 1 && grid->model()->rowCount() <= 2);
    QCOMPARE(grid->model()->index(grid->currentIndex().row(), 0).data(Qt::UserRole).toInt(),
             int(DatabaseKind::H2));
    for (int row = 0; row < grid->model()->rowCount(); ++row)
        QVERIFY2(grid->model()->index(row, 1).data().toString().startsWith(QString("JDBC")),
                 qPrintable(grid->model()->index(row, 1).data().toString()));

    QString resumedFromMain;
    QTimer::singleShot(20, &window, [&] {
        if (auto* resumed = qobject_cast<QDialog*>(QApplication::activeModalWidget())) {
            auto* name = resumed->findChild<QLineEdit*>("connectionName");
            auto* manage = resumed->findChild<QPushButton*>("manageConnectionDriver");
            if (!name || !manage) {
                resumed->reject();
                return;
            }
            resumedFromMain = name->text();
            manage->click();
        }
    });
    newConnection->trigger();
    QTRY_COMPARE(resumedFromMain, QString("Unsaved H2 connection draft"));
    QCOMPARE(tabs->currentWidget(), pane);
    QVERIFY(back->isVisible());

    QString restoredName, restoredJar;
    const auto captureDraft = [&] {
        if (auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget())) {
            if (auto* name = dialog->findChild<QLineEdit*>("connectionName")) restoredName = name->text();
            if (auto* jar = dialog->findChild<QLineEdit*>("connection_jdbcDriverJar")) restoredJar = jar->text();
            dialog->reject();
        }
    };
    if (jdbcBridgeSupported()) {
        auto* chooseJar = pane->findChild<QPushButton*>("chooseConnectionDriverJar");
        QVERIFY(chooseJar && chooseJar->isVisible());
        QFile jar(directory.filePath("fixture.jar"));
        QVERIFY(jar.open(QIODevice::WriteOnly));
        jar.close();
        QTimer::singleShot(0, &window, [&] {
            if (auto* picker = qobject_cast<QFileDialog*>(QApplication::activeModalWidget())) {
                picker->selectFile(jar.fileName());
                QMetaObject::invokeMethod(picker, "accept", Qt::DirectConnection);
            }
        });
        chooseJar->click();
        QTimer::singleShot(20, &window, captureDraft);
        QTRY_COMPARE(restoredJar, jar.fileName());
    } else {
        QTimer::singleShot(20, &window, captureDraft);
        back->click();
    }
    QTRY_COMPARE(restoredName, QString("Unsaved H2 connection draft"));
    QVERIFY(!back->isVisible());
    navigation->setCurrentRow(2);
    QVERIFY(path->isVisible());
    QCOMPARE(QDir::fromNativeSeparators(path->text()), driverPackagesDirectory());
    auto* total = pane->findChild<QLabel*>("driverStorageTotal");
    const auto values = pane->findChildren<QLabel*>("driverStorageValue");
    QVERIFY(total && total->isVisible());
    QCOMPARE(values.size(), 4);
    QTRY_VERIFY(total->text() != QString("计算中…"));
    for (auto* value : values) QVERIFY(!value->text().isEmpty() && value->isVisible());
    if (!preview.isEmpty())
        QVERIFY(window.grab().save(QDir(preview).filePath("driver-storage.png")));
    QCOMPARE(window.findChild<QueryService*>()->sessionCount(), 0);
    QVERIFY(window.close());

    MainWindow restored(withSqliteFixture(directory.path()));
    auto* restoredTabs = restored.findChild<QTabWidget*>("queryTabs");
    QCOMPARE(restoredTabs->currentWidget()->objectName(), QString("driverManagerPane"));
    QCOMPARE(restoredTabs->currentWidget()->findChild<QListWidget*>("driverSections")->currentRow(), 2);
    emit restoredTabs->tabCloseRequested(restoredTabs->currentIndex());
    QTRY_COMPARE(restoredTabs->count(), previousTabs);
}

void UiTest::serverAccountsWorkspaceScopeAndRestore() {
    quesail::ConnectionProfile profile;
    profile.id = "owned-account-workspace";
    profile.name = "Owned fixture";
    profile.driver = quesail::DatabaseKind::PostgreSQL;
    int connections = 0;
    ServerAccountsPane pane(profile, "owned", [&]() -> std::optional<quesail::ConnectionProfile> {
        ++connections;
        return {};
    });
    pane.restoreState({{"filter","owned"}, {"type",2}});
    QCOMPARE(connections,0);
    const auto state = pane.sessionState();
    QCOMPARE(state["kind"].toString(),QString("serverAccounts"));
    QCOMPARE(state["database"].toString(),QString("owned"));
    QCOMPARE(state["filter"].toString(),QString("owned"));
    QCOMPARE(state["type"].toInt(),2);
    auto *newRole = pane.findChild<QToolButton *>("serverAccountNewRole");
    auto *newUser = pane.findChild<QToolButton *>("serverAccountNewUser");
    QVERIFY(newRole && newUser);
    pane.resize(900, 600);
    pane.show();
    const auto checkAccountDialog = [&](QToolButton *trigger, const QString &expectedTitle,
                                        int expectedVisible, int expectedHidden) {
        bool inspected = false;
        int visibleInputs = 0;
        int hiddenInputs = 0;
        int minWidth = 0;
        QString actualTitle;
        QTimer::singleShot(0, &pane, [&] {
            auto *modal = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (modal) {
                QApplication::processEvents();
                actualTitle = modal->windowTitle();
                for (const auto *edit : modal->findChildren<QLineEdit *>()) {
                    if (!edit->isHidden() && edit->isVisible()) {
                        ++visibleInputs;
                        minWidth = minWidth == 0 ? edit->geometry().width()
                                                 : qMin(minWidth, edit->geometry().width());
                    } else {
                        ++hiddenInputs;
                    }
                }
                inspected = true;
                modal->reject();
            }
        });
        emit trigger->clicked();
        QVERIFY(inspected);
        QCOMPARE(actualTitle, expectedTitle);
        QCOMPARE(visibleInputs, expectedVisible);
        QCOMPARE(hiddenInputs, expectedHidden);
        QVERIFY2(minWidth > 100, qPrintable(QString("width=%1").arg(minWidth)));
    };
    checkAccountDialog(newRole, QStringLiteral("新建角色"), 1, 3);
    checkAccountDialog(newUser, QStringLiteral("新建用户"), 3, 1);

    auto *refresh = pane.findChild<QToolButton *>("serverAccountsRefresh");
    QVERIFY(refresh);
    refresh->click();
    QCOMPARE(connections,1);
    profile.driver = quesail::DatabaseKind::SQLite;
    ServerAccountsPane file(profile, "temporary.db", [&]() -> std::optional<quesail::ConnectionProfile> {
        ++connections;
        return {};
    });
    file.refresh();
    QCOMPARE(connections,1);
    QVERIFY(!file.findChild<QToolButton *>("serverAccountsRefresh"));
    profile.driver=quesail::DatabaseKind::SQLServer;
    ServerAccountsPane sqlServer(profile,"owned",[&]() -> std::optional<quesail::ConnectionProfile> {
        ++connections;
        return {};
    });
    sqlServer.restoreState({{"realm",1}});
    QCOMPARE(sqlServer.sessionState()["realm"].toInt(),1);
    QCOMPARE(connections,1);
}

void UiTest::serverAccountsDisplaysRoleMembership() {
    const auto port=qEnvironmentVariableIntValue("QUESAIL_OWNED_ACCOUNTS_UI_PORT");
    if (!port) QSKIP("Set an isolated PostgreSQL UI fixture port");
    quesail::ConnectionProfile profile;
    profile.id="owned-account-ui";
    profile.name="测试工作区";
    profile.driver=quesail::DatabaseKind::PostgreSQL;
    profile.host="127.0.0.1";
    profile.port=port;
    profile.user="postgres";
    profile.database="postgres";
    profile.tls=false;
    profile.credentialSource=quesail::CredentialSource::Passwordless;
    ServerAccountsPane pane(profile,"postgres",[profile] { return std::optional(profile); });
    pane.resize(1100,680);
    pane.show();
    pane.restoreState({{"filter","quesail_demo"}});
    pane.refresh();
    auto *tree=pane.findChild<QTreeView *>("serverAccountsList");
    auto *details=pane.findChild<QPlainTextEdit *>("serverAccountPermissions");
    QVERIFY(tree && details);
    QTRY_COMPARE(tree->model()->rowCount(),2);
    QTRY_VERIFY(tree->isEnabled());
    for (int i=0;i<tree->model()->rowCount();++i) {
        const auto row=tree->model()->index(i,0);
        if (row.data().toString()=="quesail_demo_reader") {
            tree->setCurrentIndex(row);
            break;
        }
    }
    QTRY_VERIFY(details->toPlainText().contains("quesail_demo_reports"));
    const auto screenshot=qEnvironmentVariable("QUESAIL_OWNED_ACCOUNTS_UI_SCREENSHOT");
    if (!screenshot.isEmpty()) QVERIFY(pane.grab().save(screenshot));
}

void UiTest::mysqlAccountWorkspaceDoesNotAutoConnectAndShowsGrants() {
    using namespace quesail;
    ConnectionProfile profile;
    profile.id = "owned-mysql-account-preview";
    profile.name = "测试工作区";
    profile.driver = DatabaseKind::MySQL;
    profile.host = "localhost";
    profile.user = "root";
    profile.credentialSource = CredentialSource::Passwordless;
    profile.advanced.socketFile = qEnvironmentVariable("QUESAIL_ACCOUNTS_PREVIEW_SOCKET");
    profile.tls = false;
    int connections = 0;
    MySqlAccountsPane pane(profile, [&]() -> std::optional<ConnectionProfile> {
        ++connections;
        if (profile.advanced.socketFile.isEmpty()) return {};
        return profile;
    });
    pane.restoreState({{"filter","demo"}, {"statusFilter", 0}});
    QCOMPARE(connections, 0);
    QCOMPARE(pane.sessionState()["kind"].toString(), QString("mysqlAccounts"));
    auto *list = pane.findChild<QTreeView *>("mysqlAccountList");
    auto *grants = pane.findChild<QPlainTextEdit *>("mysqlAccountGrantStatements");
    auto *grant = pane.findChild<QToolButton *>("mysqlPrivilegeGrant");
    QVERIFY(list && grants && grant);
    QVERIFY(!grant->isEnabled());
    if (profile.advanced.socketFile.isEmpty()) return;

    pane.resize(1180, 760);
    pane.show();
    pane.findChild<QToolButton *>("mysqlAccountsRefresh")->click();
    QTRY_COMPARE(list->model()->rowCount(), 3);
    QTRY_VERIFY(grants->toPlainText().contains("GRANT"));
    auto *scope = pane.findChild<QComboBox *>("mysqlPrivilegeDatabase");
    QVERIFY(scope);
    scope->setCurrentText("preview_sales");
    auto *rights = pane.findChild<QTreeView *>("mysqlPrivilegeChecklist");
    QVERIFY(rights);
    QVERIFY(rights->model()->setData(rights->model()->index(0, 0), Qt::Checked, Qt::CheckStateRole));
    QTRY_VERIFY(grant->isEnabled());
    const auto screenshot = qEnvironmentVariable("QUESAIL_ACCOUNTS_PREVIEW_PATH");
    if (!screenshot.isEmpty()) QVERIFY(pane.grab().save(screenshot));
    QString generated;
    QTimer::singleShot(0, &pane, [&] {
        auto *dialog = pane.findChild<QDialog *>("mysqlAccountChangePreview");
        if (!dialog) return;
        generated = dialog->findChild<QPlainTextEdit *>("mysqlAccountChangeSql")->toPlainText();
        dialog->reject();
    });
    grant->click();
    QVERIFY(generated.startsWith("GRANT SELECT ON "));
    QVERIFY(generated.contains("demo_"));
    QCOMPARE(connections, 2);
}

void UiTest::debugGutterAndExecutionDoNotChangeSql() {
    SqlEditor editor;editor.setPlainText("BEGIN\n v_total := 2;\nEND;");editor.setReadOnly(true);editor.setDebugGutterEnabled(true);editor.resize(600,240);editor.show();
    editor.setDebugBreakpoints({{2,{true,"v_total > 1"}},{3,{false,{}}}});
    editor.setDebugExecutionLine(2);QCOMPARE(editor.toPlainText(),QString("BEGIN\n v_total := 2;\nEND;"));
    bool yellow=false;for(const auto& mark:editor.extraSelections())yellow|=mark.format.background().color()==QColor("#fff0a8");QVERIFY(yellow);
    QSignalSpy toggles(&editor,&SqlEditor::debugBreakpointRequested);auto* gutter=editor.findChild<QWidget*>("sqlLineNumbers");QVERIFY(gutter);QTest::mouseClick(gutter,Qt::LeftButton,Qt::ShiftModifier,QPoint(17,editor.fontMetrics().height()+7));QCOMPARE(toggles.size(),1);QCOMPARE(toggles[0][0].toInt(),2);QVERIFY(toggles[0][1].toBool());
    editor.setDebugExecutionLine(0);for(const auto& mark:editor.extraSelections())QVERIFY(mark.format.background().color()!=QColor("#fff0a8"));
}

void UiTest::assistedDebuggerIsNonblockingAndRestoresOnlyDrafts() {
    quesail::ConnectionProfile mysql;mysql.driver=quesail::DatabaseKind::MySQL;mysql.name="Owned fixture";mysql.database="owned";
    quesail::CatalogNode node;node.kind="procedure";node.object=node.name="demo_debug";node.schema=node.database="owned";
    SourcePane mysqlPane(mysql,node,true);quesail::SourceDefinition definition;definition.exists=true;definition.node=node;definition.sql="CREATE PROCEDURE demo_debug(IN p_value INT) BEGIN SELECT p_value; END";mysqlPane.acceptDefinition(definition);mysqlPane.resize(1000,700);mysqlPane.show();
    QVERIFY(mysqlPane.findChild<QToolButton*>("debugSource")->isEnabled());
    auto* gutter=mysqlPane.editor->findChild<QWidget*>("sqlLineNumbers");QVERIFY(gutter);QTest::mouseClick(gutter,Qt::LeftButton,Qt::NoModifier,QPoint(17,mysqlPane.editor->fontMetrics().height()/2+4));
    QCOMPARE(mysqlPane.sessionState()["debugger"].toObject()["breakpoints"].toArray().size(),1);
    mysqlPane.startDebugger(mysql);QVERIFY(!mysqlPane.findChild<QDialog*>("debugAssistanceDialog"));
    QCOMPARE(mysqlPane.findChild<QTabWidget*>("sourceSections")->currentWidget(),mysqlPane.debugger);
    auto* continueButton=mysqlPane.findChild<QToolButton*>("debugContinue");QVERIFY(continueButton && !continueButton->isHidden());
    quesail::ConnectionProfile oceanBase=mysql;oceanBase.driver=quesail::DatabaseKind::OceanBase;
    SourcePane pane(oceanBase,node,true);pane.acceptDefinition(definition);pane.resize(1000,700);pane.show();
    pane.startDebugger(oceanBase);QVERIFY(!pane.findChild<QDialog*>("debugAssistanceDialog"));QVERIFY(!pane.debugging());
    auto* banner=pane.findChild<QWidget*>("debugInlineBanner");QVERIFY(banner && banner->isVisible());
    QVERIFY(pane.findChild<QToolButton*>("debugContinue")->isHidden());
    auto state=pane.sessionState();SourcePane restored(oceanBase,node,true);restored.restoreState(state);QVERIFY(!restored.debugging());QCOMPARE(restored.editor->toPlainText(),definition.sql);QVERIFY(!restored.dirty());
}

void UiTest::debuggerPausedPresentationKeepsDefinition() {
    using namespace quesail;ConnectionProfile profile;profile.driver=DatabaseKind::PostgreSQL;profile.name="Owned test";
    CatalogNode node;node.kind="function";node.object=node.name="calculate_total";node.schema="public";node.key="101";SourcePane pane(profile,node,true);
    SourceDefinition definition;definition.node=node;definition.exists=true;definition.sql="CREATE FUNCTION public.calculate_total(p_value integer) RETURNS integer LANGUAGE plpgsql AS $body$\nDECLARE\n v_total integer;\nBEGIN\n v_total := p_value + 1;\n RETURN v_total;\nEND;\n$body$;";pane.acceptDefinition(definition);
    DebugBreakpoint bp;bp.routine=node.object;bp.schema=node.schema;bp.key=node.key;bp.line=5;pane.debugger->restoreState({{"breakpoints",QJsonArray{debugBreakpointJson(bp)}}});
    DebugSnapshot snapshot;snapshot.state=DebugState::Paused;snapshot.routine=node.object;snapshot.schema="public";snapshot.sourceKey="101";snapshot.line=5;snapshot.source="\nDECLARE\n v_total integer;\nBEGIN\n v_total := p_value + 1;\n RETURN v_total;\nEND;";
    DebugVariable value;value.name="v_total";value.type="integer";value.value="3";value.changed=true;snapshot.variables<<value;value.name="p_value";value.value="2";value.changed=false;value.parameter=true;snapshot.variables<<value;snapshot.frames.push_back({0,5,node.object,"public","101","p_value=2"});snapshot.frames.push_back({1,7,"run_report","public","102",{}});
    auto* controller=pane.debugger->findChild<DebugController*>();QVERIFY(controller);controller->snapshotReady(snapshot);auto* sections=pane.findChild<QTabWidget*>("sourceSections");sections->setCurrentWidget(pane.debugger);pane.resize(1180,820);pane.show();QTest::qWait(30);
    QCOMPARE(pane.editor->toPlainText(),definition.sql);QVERIFY(!pane.dirty());auto* code=pane.findChild<SqlEditor*>("debugSourceEditor");QVERIFY(code);bool execution=false,sourceExecution=false;for(const auto& mark:code->extraSelections())execution|=mark.cursor.blockNumber()==4 && mark.format.background().color()==QColor("#fff0a8");for(const auto& mark:pane.editor->extraSelections())sourceExecution|=mark.cursor.blockNumber()==4 && mark.format.background().color()==QColor("#fff0a8");QVERIFY(execution && sourceExecution);
    auto* panels=pane.findChild<QTabWidget*>("debugPanels");auto* variables=qobject_cast<QTreeView*>(panels->widget(0));QVERIFY(variables);QCOMPARE(variables->model()->rowCount(),1);QCOMPARE(variables->model()->index(0,2).data().toString(),QString("3"));
    auto* keymap=pane.findChild<QComboBox*>("debugKeymap");auto* togglePanels=pane.findChild<QToolButton*>("debugTogglePanels");QVERIFY(keymap && togglePanels);QTRY_VERIFY(!keymap->geometry().intersects(togglePanels->geometry()));
    auto image=qEnvironmentVariable("QUESAIL_DEBUGGER_PREVIEW");if(!image.isEmpty())QVERIFY(pane.grab().save(image));
}

void UiTest::splTraceControlsKeepTheSavedRoutineSeparateFromTheDraft() {
    using namespace quesail;
    ConnectionProfile profile;
    profile.driver = DatabaseKind::Informix;
    CatalogNode node;
    node.kind = "procedure";
    node.object = node.name = "trace_fixture";
    node.database = "owned";
    node.schema = "tester";
    SourceDefinition definition;
    definition.exists = true;
    definition.node = node;
    definition.sql = "CREATE PROCEDURE trace_fixture()\n\nEND PROCEDURE;";
    definition.creationContext = {{"language", "SPL"}, {"owner", "tester"},
                                  {"sessionUser", "tester"}};
    SourcePane pane(profile, node, true);
    pane.acceptDefinition(definition);
    pane.resize(1100, 700);
    pane.show();
    pane.startDebugger(profile);
    auto *sections = pane.findChild<QTabWidget *>("sourceSections");
    QCOMPARE(sections->currentWidget(), pane.debugger);
    auto *call = pane.findChild<QToolButton *>("debugSplCall");
    auto *stop = pane.findChild<QToolButton *>("debugSplTraceStop");
    QVERIFY(call && call->isEnabled());
    QVERIFY(stop && stop->isEnabled());
    QVERIFY(!pane.findChild<QToolButton *>("debugCreateLog"));
    QSignalSpy calls(&pane, &SourcePane::debugQueryRequested);
    call->click();
    QCOMPARE(calls.size(), 1);
    QCOMPARE(calls[0][0].toString(), QString("EXECUTE PROCEDURE \"trace_fixture\"();"));
    auto cursor = pane.editor->textCursor();
    cursor.movePosition(QTextCursor::Start);
    cursor.movePosition(QTextCursor::NextBlock);
    pane.editor->setTextCursor(cursor);
    stop->click();
    QCOMPARE(pane.editor->toPlainText(), QString("CREATE PROCEDURE trace_fixture()\nTRACE OFF;\n\nEND PROCEDURE;"));
    QVERIFY(pane.dirty());
    QVERIFY(!call->isEnabled());
    QCOMPARE(pane.baseline.sql, definition.sql);
}

void UiTest::oracleDebugSourceUsesServerLineNumbersBeforeStarting(){
    using namespace quesail;ConnectionProfile p;p.driver=DatabaseKind::Oracle;CatalogNode n;n.kind="function";n.schema="OWNER";n.object=n.name="DEMO";SourcePane pane(p,n,true);
    SourceDefinition d;d.exists=true;d.node=n;d.sql="\n  CREATE OR REPLACE EDITIONABLE FUNCTION OWNER.DEMO RETURN NUMBER IS\nBEGIN\n RETURN 1;\nEND;";d.debugSql="FUNCTION DEMO RETURN NUMBER IS\nBEGIN\n RETURN 1;\nEND;\n";pane.acceptDefinition(d);
    auto* code=pane.findChild<SqlEditor*>("debugSourceEditor");QVERIFY(code);QCOMPARE(code->toPlainText(),d.debugSql);QCOMPARE(pane.editor->toPlainText(),d.sql);auto state=pane.sessionState();QCOMPARE(state["debugSql"].toString(),d.debugSql);SourcePane restored(p,n,true);restored.restoreState(state);QCOMPARE(restored.findChild<SqlEditor*>("debugSourceEditor")->toPlainText(),d.debugSql);QVERIFY(!restored.debugging());
}

void UiTest::debuggerDraftsRetainBreakpointsButNoInvocationOrValues() {
    SqlEditor source;DebugPane pane(&source);QJsonArray bps{QJsonObject{{"routine","demo"},{"schema","public"},{"key","101"},{"line",4},{"condition","x > 1"},{"hitCount",2},{"enabled",false}}};
    pane.restoreState({{"breakpoints",bps},{"watches",QJsonArray{"x","x + 1"}},{"runId","0123456789abcdef0123456789abcdef"},{"guideSeen",true}});
    auto state=pane.sessionState();QCOMPARE(state["breakpoints"].toArray().size(),1);QCOMPARE(state["watches"].toArray().size(),2);QVERIFY(!state.contains("invocation"));QVERIFY(!state.contains("variables"));QVERIFY(!pane.active());
}

void UiTest::compactToolbarFitsTemporaryActionsAndRestoresCommands() {
    using namespace quesail::ui;
    OverflowStrip strip;
    auto* first = new Button("打开 SQL");
    auto* second = new Button("保存到查询库");
    auto* busy = new Button("停止加载目录");
    busy->setMinimumWidth(180);
    busy->hide();
    for (auto* button : {first, second, busy})
        strip.row()->addWidget(button);
    strip.complete({first, second});
    applyTheme(&strip);
    strip.ensurePolished();
    const auto margins = strip.row()->contentsMargins();
    QCOMPARE(margins.left(), 4);
    QCOMPARE(margins.right(), 4);
    QCOMPARE(strip.row()->spacing(), 1);
    auto* more = strip.findChild<QToolButton*>("queryToolbarMore");
    const int fullWidth = margins.left() + margins.right() + strip.row()->spacing()
        + first->sizeHint().width() + second->sizeHint().width();
    strip.resize(fullWidth, 40);
    strip.show();
    QTRY_VERIFY(first->isVisible() && second->isVisible() && more->isHidden());
    strip.resize(fullWidth + busy->minimumWidth() - 8, 40);
    busy->show();
    QTRY_VERIFY(more->isVisible() && second->isHidden());
    QVERIFY(busy->isVisible());
    busy->hide();
    QTRY_VERIFY(first->isVisible() && second->isVisible() && more->isHidden());
}

void UiTest::queryToolbarOverflowKeepsHiddenCommandsReachable() {
    quesail::ui::OverflowStrip strip;QList<QToolButton*> buttons;int clicks=0;
    for(int i=0;i<8;++i){auto* b=new quesail::ui::Button(QString("操作 %1").arg(i));strip.row()->addWidget(b);buttons.push_back(b);connect(b,&QToolButton::clicked,this,[&]{++clicks;});}
    buttons.back()->setCheckable(true);
    buttons.back()->setChecked(true);
    quesail::ui::setButtonIcon(buttons.back(), quesail::ui::QuickActionIcon::LayoutBeside);
    strip.complete(buttons);strip.resize(200,45);strip.show();auto* more=strip.findChild<QToolButton*>("queryToolbarMore");QTRY_VERIFY(more->isVisible());QVERIFY(buttons.back()->isHidden());
    QCOMPARE(more->text(), QString("更多"));
    QCOMPARE(more->menu()->objectName(), QString("toolbarPopup"));
    more->menu()->popup(strip.mapToGlobal(QPoint(0,40)));
    QTRY_VERIFY(!more->menu()->actions().isEmpty());
    auto* action=more->menu()->actions().back();
    QCOMPARE(action->text(),QString("操作 7"));
    QVERIFY(!action->icon().pixmap(16,16).isNull());
    QVERIFY(action->isCheckable() && action->isChecked());
    QCOMPARE(action->icon().pixmap(16, 16).toImage(),
             quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Check, false).pixmap(16, 16).toImage());
    const auto rightEdge = more->mapToGlobal(QPoint(more->width(), 0)).x();
    QCOMPARE(more->menu()->geometry().right() + 1, rightEdge);
    action->trigger();
    more->menu()->hide();
    QCOMPARE(clicks,1);
    QVERIFY(!buttons.back()->isChecked());
    strip.resize(2400,45);QTRY_VERIFY(!more->isVisible());for(auto* b:buttons)QVERIFY(!b->isHidden());
}

void UiTest::scriptDdlDeclarationsParticipateInEditorChecks() {
  using namespace quesail;auto token=std::make_shared<std::atomic_bool>(false);
  auto checked=checkEditorSql("CREATE TABLE script_owned(id INTEGER);ALTER TABLE script_owned ADD COLUMN title TEXT;SELECT missing FROM script_owned;",DatabaseKind::PostgreSQL,{},{},token);
  QVERIFY(std::any_of(checked.diagnostics.begin(),checked.diagnostics.end(),[](const auto &d){return d.error && d.message.contains("missing");}));
  checked=checkEditorSql("CREATE TABLE script_owned(id INTEGER);SELECT id FROM script_owned;",DatabaseKind::PostgreSQL,{},{},token);QVERIFY(checked.diagnostics.isEmpty());
  checked=checkEditorSql("CREATE TABLE script_owned(id INTEGER);DROP TABLE script_owned;SELECT id FROM script_owned;",DatabaseKind::PostgreSQL,{},{},token);QVERIFY(!checked.diagnostics.isEmpty());QVERIFY(checked.diagnostics.back().error);
  const QString versions = "UPDATE script_owned SET id=1 RETURNING WITH (OLD AS was) was.id;";
  quesail::sql::compiler::ServerVersionOptions server;
  server.postgresMajor = 17;
  checked = checkEditorSql(versions, DatabaseKind::PostgreSQL, {}, {}, token, {}, false, server);
  QVERIFY(std::any_of(checked.diagnostics.begin(), checked.diagnostics.end(), [&](const auto &issue) {
      return issue.error && issue.message.contains("PostgreSQL 18") &&
          versions.mid(issue.begin, issue.end - issue.begin) == "WITH";
  }));
  server.postgresMajor = 18;
  checked = checkEditorSql(versions, DatabaseKind::PostgreSQL, {}, {}, token, {}, false, server);
  QVERIFY(std::none_of(checked.diagnostics.cbegin(), checked.diagnostics.cend(),
                       [](const auto &d) { return d.ruleId.isEmpty(); }));
  const QString oracle = "CREATE TABLE IF NOT EXISTS sample_table (id NUMBER);";
  server = compilerServerVersions(DatabaseKind::Oracle, DatabaseVersion::Auto, DatabaseVersion::Oracle19, "19.27.0");
  checked = checkEditorSql(oracle, DatabaseKind::Oracle, {}, {}, token, {}, false, server);
  QVERIFY(std::any_of(checked.diagnostics.begin(), checked.diagnostics.end(), [&](const auto &issue) {
    return issue.error && issue.message.contains("19.28") &&
        oracle.mid(issue.begin, issue.end - issue.begin) == "IF";
  }));
  server = compilerServerVersions(DatabaseKind::Oracle, DatabaseVersion::Auto, DatabaseVersion::Oracle19, "19.28.0");
  checked = checkEditorSql(oracle, DatabaseKind::Oracle, {}, {}, token, {}, false, server);
  QVERIFY(checked.diagnostics.isEmpty());
}

void UiTest::dataGeneratorMultiTableFkOrderingAndBatchGeneration() {
    using namespace quesail;
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto dataDir = withSqliteFixture(directory.path());

    ConnectionProfile sqlite;
    sqlite.id = QStringLiteral("dg-multi-sqlite");
    sqlite.name = QStringLiteral("Multi FK SQLite");
    sqlite.driver = DatabaseKind::SQLite;
    sqlite.database = directory.filePath(QStringLiteral("fk_batch.db"));
    {
        sqlite3 *handle = nullptr;
        QCOMPARE(sqlite3_open(sqlite.database.toUtf8().constData(), &handle), SQLITE_OK);
        sqlite3_close(handle);
        auto db = connectDatabase(sqlite);
        const QString ddl = QStringLiteral(
            "PRAGMA foreign_keys = ON;"
            "CREATE TABLE departments (id INTEGER PRIMARY KEY AUTOINCREMENT, name TEXT NOT NULL);"
            "CREATE TABLE employees (id INTEGER PRIMARY KEY AUTOINCREMENT, dept_id INTEGER NOT NULL REFERENCES departments(id), full_name TEXT NOT NULL);"
            "CREATE TABLE tasks (id INTEGER PRIMARY KEY AUTOINCREMENT, emp_id INTEGER NOT NULL REFERENCES employees(id), title TEXT NOT NULL);");
        for (const QString &stmt : ddl.split(QLatin1Char(';'), Qt::SkipEmptyParts)) {
            const auto res = db->execute(stmt, {}, cancellation());
            QVERIFY2(res.error.isEmpty(), qPrintable(res.error));
        }
    }

    QVector<ConnectionProfile> profiles{sqlite};
    QueryService service;
    int mutatedCount = 0;
    DataGeneratorPane pane(
        &profiles,
        [&](const QString &id) -> std::optional<ConnectionProfile> {
            for (const auto &p : profiles) {
                if (p.id == id) return p;
            }
            return std::nullopt;
        },
        service,
        dataDir,
        {},
        {},
        [&](const QString &id) {
            if (id == sqlite.id) ++mutatedCount;
        });
    pane.resize(1100, 760);
    pane.show();
    QVERIFY(QTest::qWaitForWindowExposed(&pane));

    QString unexpectedModalText;
    QTimer modalWatchdog;
    connect(&modalWatchdog, &QTimer::timeout, &pane, [&] {
        if (auto *dlg = qobject_cast<quesail::ui::MessageDialog *>(QApplication::activeModalWidget())) {
            unexpectedModalText = dlg->windowTitle() + QStringLiteral(": ") + dlg->text();
            qWarning().noquote() << "Unexpected MessageDialog:" << unexpectedModalText;
            dlg->reject();
        }
    });
    modalWatchdog.start(50);

    auto *relGenMode = pane.findChild<QComboBox *>(QStringLiteral("dgRelGenMode"));
    auto *multiTableList = pane.findChild<QTableWidget *>(QStringLiteral("dgRelMultiTableList"));
    auto *sortBtn = pane.findChild<QToolButton *>(QStringLiteral("dgSortByFkBtn"));
    auto *orderHint = pane.findChild<QLabel *>(QStringLiteral("dgRelMultiOrderHint"));
    auto *previewBtn = pane.findChild<QToolButton *>(QStringLiteral("dgPreviewBtn"));
    auto *runBtn = pane.findChild<QToolButton *>(QStringLiteral("dgRunBtn"));
    auto *previewEditor = pane.findChild<SqlEditor *>(QStringLiteral("dgPreviewEditor"));
    QVERIFY(relGenMode && multiTableList && sortBtn && orderHint && previewBtn && runBtn && previewEditor);

    QTRY_VERIFY_WITH_TIMEOUT(multiTableList->rowCount() == 3, 5000);
    relGenMode->setCurrentIndex(relGenMode->findData(QStringLiteral("multi")));
    QVERIFY(multiTableList->isVisible());

    // Auto-sort resolves parent-child FK topology on entering multi-table mode before manual click
    QTRY_VERIFY_WITH_TIMEOUT(
        orderHint->text().contains(QStringLiteral("departments -> employees -> tasks")) &&
            !orderHint->text().contains(QStringLiteral("警告")),
        5000);
    QCOMPARE(multiTableList->item(0, 0)->text(), QStringLiteral("departments"));
    QCOMPARE(multiTableList->item(1, 0)->text(), QStringLiteral("employees"));
    QCOMPARE(multiTableList->item(2, 0)->text(), QStringLiteral("tasks"));

    // Configure per-table row counts: departments=3, employees=6, tasks=9
    for (int r = 0; r < multiTableList->rowCount(); ++r) {
        const QString tbl = multiTableList->item(r, 0)->text();
        if (tbl == QLatin1String("departments"))
            multiTableList->item(r, 1)->setText(QStringLiteral("3"));
        else if (tbl == QLatin1String("employees"))
            multiTableList->item(r, 1)->setText(QStringLiteral("6"));
        else if (tbl == QLatin1String("tasks"))
            multiTableList->item(r, 1)->setText(QStringLiteral("9"));
    }

    // Verify missing/unchecked parent warning when departments is unchecked
    for (int r = 0; r < multiTableList->rowCount(); ++r) {
        if (multiTableList->item(r, 0)->text() == QLatin1String("departments"))
            multiTableList->item(r, 0)->setCheckState(Qt::Unchecked);
    }
    sortBtn->click();
    QTRY_VERIFY_WITH_TIMEOUT(orderHint->text().contains(QStringLiteral("departments")) &&
                                 orderHint->text().contains(QStringLiteral("警告")),
                             5000);

    // Re-check departments and sort -> departments -> employees -> tasks
    for (int r = 0; r < multiTableList->rowCount(); ++r) {
        if (multiTableList->item(r, 0)->text() == QLatin1String("departments"))
            multiTableList->item(r, 0)->setCheckState(Qt::Checked);
    }
    sortBtn->click();
    QTRY_VERIFY_WITH_TIMEOUT(
        previewBtn->isEnabled() && orderHint->text().contains(QStringLiteral("departments -> employees -> tasks")) &&
            !orderHint->text().contains(QStringLiteral("警告")),
        5000);
    QCOMPARE(multiTableList->item(0, 0)->text(), QStringLiteral("departments"));
    QCOMPARE(multiTableList->item(1, 0)->text(), QStringLiteral("employees"));
    QCOMPARE(multiTableList->item(2, 0)->text(), QStringLiteral("tasks"));
    QCOMPARE(multiTableList->item(0, 2)->text(), QStringLiteral("1"));
    QCOMPARE(multiTableList->item(1, 2)->text(), QStringLiteral("2"));
    QCOMPARE(multiTableList->item(2, 2)->text(), QStringLiteral("3"));
    QVERIFY(multiTableList->item(1, 3)->text().contains(QStringLiteral("departments")));
    QVERIFY(multiTableList->item(2, 3)->text().contains(QStringLiteral("employees")));

    // Preview does not mutate DB and orders SQL parent -> child
    previewBtn->click();
    QTRY_VERIFY_WITH_TIMEOUT(previewEditor->toPlainText().contains(QStringLiteral("INSERT INTO")), 5000);
    const QString previewSql = previewEditor->toPlainText();
    const int posDept = previewSql.indexOf(QStringLiteral("departments"));
    const int posEmp = previewSql.indexOf(QStringLiteral("employees"));
    const int posTask = previewSql.indexOf(QStringLiteral("tasks"));
    QVERIFY(posDept >= 0 && posDept < posEmp && posEmp < posTask);
    {
        auto db = connectDatabase(sqlite);
        QCOMPARE(db->execute(QStringLiteral("SELECT count(*) FROM departments"), {}, cancellation()).rows[0][0].toInt(), 0);
    }

    // Execute batch generation in topological order and verify DB counts & FK integrity
    runBtn->click();
    QTRY_VERIFY_WITH_TIMEOUT(mutatedCount == 1, 8000);
    {
        auto db = connectDatabase(sqlite);
        QCOMPARE(db->execute(QStringLiteral("SELECT count(*) FROM departments"), {}, cancellation()).rows[0][0].toInt(), 3);
        QCOMPARE(db->execute(QStringLiteral("SELECT count(*) FROM employees"), {}, cancellation()).rows[0][0].toInt(), 6);
        QCOMPARE(db->execute(QStringLiteral("SELECT count(*) FROM tasks"), {}, cancellation()).rows[0][0].toInt(), 9);
        QCOMPARE(db->execute(QStringLiteral("SELECT count(*) FROM employees e LEFT JOIN departments d ON d.id = e.dept_id WHERE d.id IS NULL"),
                             {}, cancellation()).rows[0][0].toInt(), 0);
        QCOMPARE(db->execute(QStringLiteral("SELECT count(*) FROM tasks t LEFT JOIN employees e ON e.id = t.emp_id WHERE e.id IS NULL"),
                             {}, cancellation()).rows[0][0].toInt(), 0);
    }

    // Verify reverse-alphabetical FK reordering (z_parent before a_child) & cycle detection warning
    ConnectionProfile cycleDb;
    cycleDb.id = QStringLiteral("dg-multi-cycle");
    cycleDb.name = QStringLiteral("Cycle FK SQLite");
    cycleDb.driver = DatabaseKind::SQLite;
    cycleDb.database = directory.filePath(QStringLiteral("fk_cycle.db"));
    {
        sqlite3 *handle = nullptr;
        QCOMPARE(sqlite3_open(cycleDb.database.toUtf8().constData(), &handle), SQLITE_OK);
        sqlite3_close(handle);
        auto db = connectDatabase(cycleDb);
        const QString ddl = QStringLiteral(
            "CREATE TABLE z_parent (id INTEGER PRIMARY KEY AUTOINCREMENT, name TEXT);"
            "CREATE TABLE a_child (id INTEGER PRIMARY KEY AUTOINCREMENT, p_id INTEGER REFERENCES z_parent(id));"
            "CREATE TABLE cyc_a (id INTEGER PRIMARY KEY, b_id INTEGER REFERENCES cyc_b(id));"
            "CREATE TABLE cyc_b (id INTEGER PRIMARY KEY, a_id INTEGER REFERENCES cyc_a(id));");
        for (const QString &stmt : ddl.split(QLatin1Char(';'), Qt::SkipEmptyParts))
            QVERIFY(db->execute(stmt, {}, cancellation()).error.isEmpty());
    }
    profiles.append(cycleDb);
    pane.refreshConnections();
    auto *connSelect = pane.findChild<QComboBox *>(QStringLiteral("dgConnectionSelect"));
    QVERIFY(connSelect);
    connSelect->setCurrentIndex(connSelect->findData(cycleDb.id));
    QTRY_VERIFY_WITH_TIMEOUT(multiTableList->rowCount() == 4, 5000);
    sortBtn->click();
    QTRY_VERIFY_WITH_TIMEOUT(orderHint->text().contains(QStringLiteral("警告")) &&
                                 orderHint->text().contains(QStringLiteral("cyc_")),
                             5000);
    int zParentRow = -1;
    int aChildRow = -1;
    for (int r = 0; r < multiTableList->rowCount(); ++r) {
        const QString tbl = multiTableList->item(r, 0)->text();
        if (tbl == QLatin1String("z_parent")) zParentRow = r;
        if (tbl == QLatin1String("a_child")) aChildRow = r;
    }
    QVERIFY(zParentRow >= 0 && aChildRow >= 0 && zParentRow < aChildRow);

    // Verify uppercase / mixed-case table names keep exact case across objectSelect_, multi-table FK sort, and preview SQL
    ConnectionProfile upperDb;
    upperDb.id = QStringLiteral("dg-upper-case");
    upperDb.name = QStringLiteral("Uppercase SQLite");
    upperDb.driver = DatabaseKind::SQLite;
    upperDb.database = directory.filePath(QStringLiteral("upper_case.db"));
    {
        sqlite3 *handle = nullptr;
        QCOMPARE(sqlite3_open(upperDb.database.toUtf8().constData(), &handle), SQLITE_OK);
        char *errMsg = nullptr;
        const int rc = sqlite3_exec(
            handle,
            "CREATE TABLE \"CUSTOMERS\" (id INTEGER PRIMARY KEY, \"NAME\" TEXT NOT NULL);"
            "CREATE TABLE \"ORDER_ITEMS\" (id INTEGER PRIMARY KEY, customer_id INTEGER NOT NULL REFERENCES \"CUSTOMERS\"(id));"
            "CREATE TABLE \"MixedCase_Log\" (id INTEGER PRIMARY KEY, msg TEXT);",
            nullptr, nullptr, &errMsg);
        if (errMsg) sqlite3_free(errMsg);
        sqlite3_close(handle);
        QCOMPARE(rc, SQLITE_OK);
    }
    auto *objectSelect = pane.findChild<QComboBox *>(QStringLiteral("dgObjectSelect"));
    auto *statusLabel = pane.findChild<QLabel *>(QStringLiteral("dgStatusLabel"));
    QVERIFY(objectSelect && statusLabel);
    relGenMode->setCurrentIndex(relGenMode->findData(QStringLiteral("single")));
    profiles.append(upperDb);
    pane.refreshConnections();
    connSelect->setCurrentIndex(connSelect->findData(upperDb.id));
    QTRY_VERIFY_WITH_TIMEOUT(objectSelect->count() == 3 && multiTableList->rowCount() == 3, 5000);
    QVERIFY(objectSelect->findText(QStringLiteral("CUSTOMERS"), Qt::MatchFixedString | Qt::MatchCaseSensitive) >= 0);
    QVERIFY(objectSelect->findText(QStringLiteral("ORDER_ITEMS"), Qt::MatchFixedString | Qt::MatchCaseSensitive) >= 0);
    QVERIFY(objectSelect->findText(QStringLiteral("MixedCase_Log"), Qt::MatchFixedString | Qt::MatchCaseSensitive) >= 0);

    const int orderItemsIdx = objectSelect->findText(QStringLiteral("ORDER_ITEMS"), Qt::MatchFixedString | Qt::MatchCaseSensitive);
    QVERIFY(orderItemsIdx >= 0);
    objectSelect->setCurrentIndex(orderItemsIdx);
    QTRY_VERIFY_WITH_TIMEOUT(statusLabel->text().contains(QStringLiteral("ORDER_ITEMS")), 5000);

    relGenMode->setCurrentIndex(relGenMode->findData(QStringLiteral("multi")));
    QTRY_VERIFY_WITH_TIMEOUT(orderHint->text().contains(QStringLiteral("CUSTOMERS -> ORDER_ITEMS")) &&
        !orderHint->text().contains(QStringLiteral("MixedCase_Log")) && !orderHint->text().contains(QStringLiteral("警告")), 5000);
    QStringList multiNames;
    for (int r = 0; r < multiTableList->rowCount(); ++r) {
        const QString name = multiTableList->item(r, 0)->text(); multiNames << name;
        QCOMPARE(multiTableList->item(r, 0)->checkState(), name == QLatin1String("MixedCase_Log") ? Qt::Unchecked : Qt::Checked);
    }
    QVERIFY(multiNames.contains(QStringLiteral("CUSTOMERS"), Qt::CaseSensitive) &&
        multiNames.contains(QStringLiteral("ORDER_ITEMS"), Qt::CaseSensitive) &&
        multiNames.contains(QStringLiteral("MixedCase_Log"), Qt::CaseSensitive));

    previewBtn->click();
    QTRY_VERIFY_WITH_TIMEOUT(previewEditor->toPlainText().contains(QStringLiteral("\"ORDER_ITEMS\"")), 5000);
    QVERIFY(previewEditor->toPlainText().contains(QStringLiteral("\"CUSTOMERS\"")));

    // Error dialog offers quick navigation to offending object definition (e.g. invalid trigger) & table designer
    modalWatchdog.stop();
    ConnectionProfile triggerErrDb;
    triggerErrDb.id = QStringLiteral("dg-trigger-error-nav");
    triggerErrDb.name = QStringLiteral("Trigger Err SQLite");
    triggerErrDb.driver = DatabaseKind::SQLite;
    triggerErrDb.database = directory.filePath(QStringLiteral("trigger_err.db"));
    {
        sqlite3 *handle = nullptr;
        QCOMPARE(sqlite3_open(triggerErrDb.database.toUtf8().constData(), &handle), SQLITE_OK);
        char *errMsg = nullptr;
        const int rc = sqlite3_exec(
            handle,
            "CREATE TABLE order_items (id INTEGER PRIMARY KEY, qty INTEGER);"
            "CREATE TRIGGER trg_order_items_audit BEFORE INSERT ON order_items BEGIN "
            "SELECT RAISE(ABORT, '对象[trg_order_items_audit]处于无效状态'); END;",
            nullptr, nullptr, &errMsg);
        if (errMsg) sqlite3_free(errMsg);
        sqlite3_close(handle);
        QCOMPARE(rc, SQLITE_OK);
    }
    QString navigatedProfile;
    quesail::CatalogNode navigatedNode;
    quesail::CatalogNode navigatedContext;
    pane.setOpenObjectDefinitionHandler([&](const QString &pid, const quesail::CatalogNode &target,
                                            const quesail::CatalogNode &ctx) {
        navigatedProfile = pid;
        navigatedNode = target;
        navigatedContext = ctx;
    });
    profiles.append(triggerErrDb);
    pane.refreshConnections();
    connSelect->setCurrentIndex(connSelect->findData(triggerErrDb.id));
    QTRY_VERIFY_WITH_TIMEOUT(multiTableList->rowCount() == 1, 5000);
    QTRY_VERIFY_WITH_TIMEOUT(orderHint->text().contains(QStringLiteral("order_items")), 5000);

    bool clickedNavBtn = false;
    QString sawRefText;
    QString sawTableText;
    QTimer errDlgTimer;
    connect(&errDlgTimer, &QTimer::timeout, &pane, [&] {
        if (auto *dlg = qobject_cast<quesail::ui::MessageDialog *>(QApplication::activeModalWidget())) {
            auto *refBtn = dlg->findChild<QPushButton *>(QStringLiteral("dgOpenErrorObjectBtn"));
            auto *tblBtn = dlg->findChild<QPushButton *>(QStringLiteral("dgOpenErrorTableBtn"));
            sawRefText = refBtn ? refBtn->text() : QString{};
            sawTableText = tblBtn ? tblBtn->text() : QString{};
            errDlgTimer.stop();
            if (refBtn) {
                clickedNavBtn = true;
                refBtn->click();
            } else {
                dlg->reject();
            }
        }
    });
    errDlgTimer.start(30);
    runBtn->click();
    QTRY_VERIFY_WITH_TIMEOUT(clickedNavBtn, 5000);
    QVERIFY2(sawRefText.contains(QStringLiteral("trg_order_items_audit")), qPrintable(sawRefText));
    QVERIFY2(sawTableText.contains(QStringLiteral("order_items")), qPrintable(sawTableText));
    QCOMPARE(navigatedProfile, triggerErrDb.id);
    QCOMPARE(navigatedNode.object, QStringLiteral("trg_order_items_audit"));
    QCOMPARE(navigatedNode.kind, QStringLiteral("trigger"));
    QCOMPARE(navigatedNode.key, QStringLiteral("order_items"));
    QCOMPARE(navigatedContext.object, QStringLiteral("order_items"));
}

void UiTest::dataGeneratorPresetsRoundTripAndValidation() {
    using namespace quesail;
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto dataDir = withSqliteFixture(directory.path());

    // 1. Core LocalStore preset API validation & password sanitization
    {
        LocalStore store(localStorePath(dataDir));
        const QJsonObject validPreset{
            {QStringLiteral("format"), QStringLiteral("quesail-data-generator-preset")},
            {QStringLiteral("version"), 1},
            {QStringLiteral("targetKind"), QStringLiteral("elasticsearch")},
            {QStringLiteral("driver"), QStringLiteral("elasticsearch")},
            {QStringLiteral("scope"), QStringLiteral("")},
            {QStringLiteral("object"), QStringLiteral("orders")},
            {QStringLiteral("password"), QStringLiteral("MUST_NEVER_BE_STORED")},
            {QStringLiteral("config"), QJsonObject{
                {QStringLiteral("count"), 50},
                {QStringLiteral("sshPassword"), QStringLiteral("ALSO_NEVER_STORED")}
            }},
            {QStringLiteral("fields"), QJsonArray{
                QJsonObject{{QStringLiteral("name"), QStringLiteral("title")},
                            {QStringLiteral("fieldType"), QStringLiteral("text")},
                            {QStringLiteral("ruleKind"), QStringLiteral("series")},
                            {QStringLiteral("ruleParam"), QStringLiteral("ord_")},
                            {QStringLiteral("nullPercent"), 0}}
            }}
        };
        QVERIFY(saveDataGeneratorPreset(store, QStringLiteral("es-core"), validPreset, false));
        QVERIFY(!saveDataGeneratorPreset(store, QStringLiteral("es-core"), validPreset, false));
        QVERIFY(saveDataGeneratorPreset(store, QStringLiteral("es-core"), validPreset, true));

        const auto storedBytes = store.document(QStringLiteral("data-generator-presets"));
        QVERIFY(storedBytes.has_value());
        QVERIFY(!storedBytes->contains("MUST_NEVER_BE_STORED"));
        QVERIFY(!storedBytes->contains("ALSO_NEVER_BE_STORED"));
        QVERIFY(!storedBytes->contains("\"password\""));

        // Invalid name / format / version / targetKind / > 1 MiB rejection
        QVERIFY_THROWS_EXCEPTION(std::runtime_error,
                                 saveDataGeneratorPreset(store, QStringLiteral("   "), validPreset, true));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error,
                                 saveDataGeneratorPreset(store, QString(121, QLatin1Char('a')), validPreset, true));
        QJsonObject badFormat = validPreset;
        badFormat.insert(QStringLiteral("format"), QStringLiteral("unknown-format"));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error,
                                 saveDataGeneratorPreset(store, QStringLiteral("bad-fmt"), badFormat, true));
        QJsonObject badKind = validPreset;
        badKind.insert(QStringLiteral("targetKind"), QStringLiteral("redis"));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error,
                                 saveDataGeneratorPreset(store, QStringLiteral("bad-kind"), badKind, true));
        QJsonObject huge = validPreset;
        huge.insert(QStringLiteral("config"), QJsonObject{{QStringLiteral("blob"), QString(1100 * 1024, QLatin1Char('x'))}});
        QVERIFY_THROWS_EXCEPTION(std::runtime_error,
                                 saveDataGeneratorPreset(store, QStringLiteral("huge"), huge, true));

        QVERIFY(deleteDataGeneratorPreset(store, QStringLiteral("es-core")));
        QVERIFY(!deleteDataGeneratorPreset(store, QStringLiteral("es-core")));
        QVERIFY(dataGeneratorPresets(store).isEmpty());

        // Legacy v1 GenerationConfiguration delete helper
        GenerationConfiguration legacyCfg{{GenerationSizeMode::Rows, QStringLiteral("10"), 42, false}, {}};
        QVERIFY(saveGenerationConfiguration(store, QStringLiteral("legacy-1"), legacyCfg, false));
        QVERIFY(generationConfigurations(store).contains(QStringLiteral("legacy-1")));
        QVERIFY(deleteGenerationConfiguration(store, QStringLiteral("legacy-1")));
        QVERIFY(!generationConfigurations(store).contains(QStringLiteral("legacy-1")));
    }

    // 2. Multi-engine DataGeneratorPane preset UI Save / Load / Delete across Relational, ES, MongoDB
    ConnectionProfile relProfile;
    relProfile.id = QStringLiteral("preset-sqlite");
    relProfile.name = QStringLiteral("Preset SQLite");
    relProfile.driver = DatabaseKind::SQLite;
    relProfile.database = directory.filePath(QStringLiteral("preset.db"));

    ConnectionProfile esProfile;
    esProfile.id = QStringLiteral("preset-es");
    esProfile.name = QStringLiteral("Preset ES");
    esProfile.driver = DatabaseKind::Elasticsearch;
    esProfile.host = QStringLiteral("127.0.0.1");
    esProfile.port = 9200;
    esProfile.credentialSource = CredentialSource::Passwordless;

    ConnectionProfile mongoProfile;
    mongoProfile.id = QStringLiteral("preset-mongo");
    mongoProfile.name = QStringLiteral("Preset Mongo");
    mongoProfile.driver = DatabaseKind::MongoDb;
    mongoProfile.host = QStringLiteral("127.0.0.1");
    mongoProfile.port = 27017;
    mongoProfile.database = QStringLiteral("app");
    mongoProfile.credentialSource = CredentialSource::Passwordless;

    QVector<ConnectionProfile> profiles{relProfile, esProfile, mongoProfile};
    QueryService service;
    DataGeneratorPane pane(&profiles, {}, service, dataDir, {}, {}, {});
    pane.resize(1100, 760);
    pane.show();
    QVERIFY(QTest::qWaitForWindowExposed(&pane));

    QString unexpectedModalText;
    QTimer modalWatchdog;
    connect(&modalWatchdog, &QTimer::timeout, &pane, [&] {
        if (auto *dlg = qobject_cast<quesail::ui::MessageDialog *>(QApplication::activeModalWidget())) {
            unexpectedModalText = dlg->windowTitle() + QStringLiteral(": ") + dlg->text();
            qWarning().noquote() << "Unexpected MessageDialog:" << unexpectedModalText;
            dlg->reject();
        }
    });
    modalWatchdog.start(50);

    auto *connSelect = pane.findChild<QComboBox *>(QStringLiteral("dgConnectionSelect"));
    auto *configStack = pane.findChild<QStackedWidget *>(QStringLiteral("dgConfigStack"));
    auto *objectSelect = pane.findChild<QComboBox *>(QStringLiteral("dgObjectSelect"));
    auto *presetSelect = pane.findChild<QComboBox *>(QStringLiteral("dgPresetSelect"));
    auto *savePresetBtn = pane.findChild<QToolButton *>(QStringLiteral("dgSavePresetBtn"));
    auto *loadPresetBtn = pane.findChild<QToolButton *>(QStringLiteral("dgLoadPresetBtn"));
    auto *deletePresetBtn = pane.findChild<QToolButton *>(QStringLiteral("dgDeletePresetBtn"));
    QVERIFY(connSelect && configStack && objectSelect && presetSelect && savePresetBtn && loadPresetBtn && deletePresetBtn);

    auto saveWithName = [&](const QString &name) {
        bool accepted = false;
        QTimer::singleShot(20, &pane, [&] {
            if (auto *dlg = qobject_cast<QInputDialog *>(QApplication::activeModalWidget())) {
                dlg->setTextValue(name);
                dlg->accept();
                accepted = true;
            }
        });
        savePresetBtn->click();
        QTRY_VERIFY_WITH_TIMEOUT(accepted, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(presetSelect->findData(name) >= 0, 3000);
    };

    // Save Relational preset
    connSelect->setCurrentIndex(connSelect->findData(relProfile.id));
    QCOMPARE(configStack->currentIndex(), 0);
    objectSelect->setEditText(QStringLiteral("employees"));
    pane.findChild<QLineEdit *>(QStringLiteral("dgRelSizeInput"))->setText(QStringLiteral("25"));
    pane.findChild<QLineEdit *>(QStringLiteral("dgRelSeedInput"))->setText(QStringLiteral("77"));
    saveWithName(QStringLiteral("rel-preset"));
    QCOMPARE(presetSelect->currentData().toString(), QStringLiteral("rel-preset"));

    // Editable Select clear button & drop-down margin must stay compact without double-padding gap.
    if (auto *objEdit = objectSelect->lineEdit()) {
        QApplication::processEvents();
        const int rightMargin = objectSelect->width() - (objEdit->geometry().x() + objEdit->geometry().width());
        QVERIFY2(rightMargin <= 28, qPrintable(QString("rightMargin=%1").arg(rightMargin)));
    }

    // Switching connections clears the selected preset rather than carrying over the previous one
    connSelect->setCurrentIndex(connSelect->findData(esProfile.id));
    QCOMPARE(configStack->currentIndex(), 1);
    QCOMPARE(presetSelect->currentIndex(), -1);
    QVERIFY(presetSelect->currentData().toString().isEmpty());
    QVERIFY(objectSelect->currentText().trimmed().isEmpty());
    objectSelect->setEditText(QStringLiteral("logs-2026"));
    pane.findChild<QLineEdit *>(QStringLiteral("dgEsCount"))->setText(QStringLiteral("42"));
    pane.findChild<QLineEdit *>(QStringLiteral("dgEsIdPrefix"))->setText(QStringLiteral("es_"));
    pane.findChild<QLineEdit *>(QStringLiteral("dgEsRouting"))->setText(QStringLiteral("tenant"));
    saveWithName(QStringLiteral("es-preset"));

    // Save MongoDB preset
    connSelect->setCurrentIndex(connSelect->findData(mongoProfile.id));
    QCOMPARE(configStack->currentIndex(), 2);
    objectSelect->setEditText(QStringLiteral("events"));
    pane.findChild<QLineEdit *>(QStringLiteral("dgMongoCount"))->setText(QStringLiteral("88"));
    pane.findChild<QLineEdit *>(QStringLiteral("dgMongoIdPrefix"))->setText(QStringLiteral("mg_"));
    pane.findChild<QCheckBox *>(QStringLiteral("dgMongoOrdered"))->setChecked(false);
    saveWithName(QStringLiteral("mongo-preset"));

    // Load Relational preset while currently on MongoDB -> switches engine & restores fields
    presetSelect->setCurrentIndex(presetSelect->findData(QStringLiteral("rel-preset")));
    loadPresetBtn->click();
    QCOMPARE(configStack->currentIndex(), 0);
    QCOMPARE(objectSelect->currentText().trimmed(), QStringLiteral("employees"));
    QCOMPARE(pane.findChild<QLineEdit *>(QStringLiteral("dgRelSizeInput"))->text(), QStringLiteral("25"));
    QCOMPARE(pane.findChild<QLineEdit *>(QStringLiteral("dgRelSeedInput"))->text(), QStringLiteral("77"));

    // Load ES preset
    presetSelect->setCurrentIndex(presetSelect->findData(QStringLiteral("es-preset")));
    loadPresetBtn->click();
    QCOMPARE(configStack->currentIndex(), 1);
    QCOMPARE(objectSelect->currentText().trimmed(), QStringLiteral("logs-2026"));
    QCOMPARE(pane.findChild<QLineEdit *>(QStringLiteral("dgEsCount"))->text(), QStringLiteral("42"));
    QCOMPARE(pane.findChild<QLineEdit *>(QStringLiteral("dgEsIdPrefix"))->text(), QStringLiteral("es_"));
    QCOMPARE(pane.findChild<QLineEdit *>(QStringLiteral("dgEsRouting"))->text(), QStringLiteral("tenant"));

    // Load MongoDB preset
    presetSelect->setCurrentIndex(presetSelect->findData(QStringLiteral("mongo-preset")));
    loadPresetBtn->click();
    QCOMPARE(configStack->currentIndex(), 2);
    QCOMPARE(objectSelect->currentText().trimmed(), QStringLiteral("events"));
    QCOMPARE(pane.findChild<QLineEdit *>(QStringLiteral("dgMongoCount"))->text(), QStringLiteral("88"));
    QCOMPARE(pane.findChild<QLineEdit *>(QStringLiteral("dgMongoIdPrefix"))->text(), QStringLiteral("mg_"));
    QVERIFY(!pane.findChild<QCheckBox *>(QStringLiteral("dgMongoOrdered"))->isChecked());

    // Verify sessionState / restoreView
    const QJsonObject savedSession = pane.sessionState();
    DataGeneratorPane restoredPane(&profiles, {}, service, dataDir, {}, {}, {});
    restoredPane.restoreView(savedSession);
    QCOMPARE(restoredPane.findChild<QStackedWidget *>(QStringLiteral("dgConfigStack"))->currentIndex(), 2);
    QCOMPARE(restoredPane.findChild<QLineEdit *>(QStringLiteral("dgMongoCount"))->text(), QStringLiteral("88"));

    // Delete ES preset and verify removal in UI and LocalStore
    presetSelect->setCurrentIndex(presetSelect->findData(QStringLiteral("es-preset")));
    deletePresetBtn->click();
    QCOMPARE(presetSelect->findData(QStringLiteral("es-preset")), -1);
    {
        const LocalStore store(localStorePath(dataDir));
        const QJsonObject presets = dataGeneratorPresets(store);
        QVERIFY(!presets.contains(QStringLiteral("es-preset")));
        QVERIFY(presets.contains(QStringLiteral("rel-preset")));
        QVERIFY(presets.contains(QStringLiteral("mongo-preset")));
    }
}

void UiTest::dataGeneratorSwitchConnectionsWithoutJdbc() {
    using namespace quesail;
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString dataDir = dir.path();

    auto makeProfile = [](const QString &id, const QString &name, DatabaseKind kind, int port) {
        ConnectionProfile p;
        p.id = id;
        p.name = name;
        p.driver = kind;
        p.host = QStringLiteral("127.0.0.1");
        p.port = port;
        p.user = QStringLiteral("tester");
        p.credentialSource = CredentialSource::Passwordless;
        p.jdbcDriverJar.clear();
        return p;
    };

    ConnectionProfile sqlite;
    sqlite.id = QStringLiteral("dg-sqlite");
    sqlite.name = QStringLiteral("SQLite");
    sqlite.driver = DatabaseKind::SQLite;
    sqlite.database = dir.filePath(QStringLiteral("local.db"));

    ConnectionProfile dameng = makeProfile(QStringLiteral("dg-dameng"), QStringLiteral("Dameng 8"), DatabaseKind::Dameng, 5236);
    ConnectionProfile oracle = makeProfile(QStringLiteral("dg-oracle"), QStringLiteral("Oracle"), DatabaseKind::Oracle, 1521);
    ConnectionProfile sqlServer = makeProfile(QStringLiteral("dg-sqlserver"), QStringLiteral("SQL Server"), DatabaseKind::SQLServer, 1433);
    ConnectionProfile kingbase = makeProfile(QStringLiteral("dg-kingbase"), QStringLiteral("Kingbase"), DatabaseKind::Kingbase, 54321);
    ConnectionProfile gaussdb = makeProfile(QStringLiteral("dg-gaussdb"), QStringLiteral("GaussDB"), DatabaseKind::GaussDb, 8000);
    ConnectionProfile trino = makeProfile(QStringLiteral("dg-trino"), QStringLiteral("Trino"), DatabaseKind::Trino, 8080);
    ConnectionProfile duckdb;
    duckdb.id = QStringLiteral("dg-duckdb");
    duckdb.name = QStringLiteral("DuckDB");
    duckdb.driver = DatabaseKind::DuckDb;
    duckdb.database = dir.filePath(QStringLiteral("duck.db"));
    ConnectionProfile customJdbc = makeProfile(QStringLiteral("dg-customjdbc"), QStringLiteral("Custom JDBC"), DatabaseKind::CustomJdbc, 0);
    customJdbc.jdbcDriverClass = QStringLiteral("org.example.Driver");
    customJdbc.jdbcConnectionUrl = QStringLiteral("jdbc:example://127.0.0.1:1234/db");

    const QVector<ConnectionProfile> supported{sqlite, dameng, oracle, sqlServer, kingbase, gaussdb, trino, duckdb};
    QVector<ConnectionProfile> profiles = supported;
    profiles.push_back(customJdbc);
    QueryService service;
    DataGeneratorPane pane(&profiles, {}, service, dataDir, {}, {}, {});
    pane.resize(1100, 760);
    pane.show();
    QVERIFY(QTest::qWaitForWindowExposed(&pane));

    auto *connSelect = pane.findChild<QComboBox *>(QStringLiteral("dgConnectionSelect"));
    auto *previewEditor = pane.findChild<SqlEditor *>(QStringLiteral("dgPreviewEditor"));
    auto *previewBtn = pane.findChild<QToolButton *>(QStringLiteral("dgPreviewBtn"));
    QVERIFY(connSelect && previewEditor && previewBtn);
    QCOMPARE(connSelect->findData(customJdbc.id), -1);

    for (const auto &p : supported) {
        const int idx = connSelect->findData(p.id);
        QVERIFY2(idx >= 0, qPrintable(p.name));
        connSelect->setCurrentIndex(idx);
        QApplication::processEvents();
        const QString preview = previewEditor->toPlainText();
        QVERIFY2(preview.contains(QLatin1String("INSERT INTO")),
                 qPrintable(p.name + QStringLiteral(" preview: ") + preview));
        previewBtn->click();
        QApplication::processEvents();
        QVERIFY2(previewEditor->toPlainText().contains(QLatin1String("INSERT INTO")),
                 qPrintable(p.name + QStringLiteral(" button preview: ") + previewEditor->toPlainText()));
    }
}

void UiTest::allSupportedDialectsDataGeneratorSmoke() {
    using namespace quesail;
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    QVector<ConnectionProfile> profiles;
    const auto &kinds = allDatabaseKinds();
    profiles.reserve(kinds.size());
    for (const DatabaseKind kind : kinds) {
        ConnectionProfile p;
        p.id = QStringLiteral("smoke-") + databaseKindKey(kind);
        p.name = databaseKindName(kind);
        p.driver = kind;
        p.credentialSource = CredentialSource::Passwordless;
        if (isFileDatabase(kind)) {
            p.database = dir.filePath(databaseKindKey(kind) + QStringLiteral(".db"));
        } else {
            p.host = QStringLiteral("127.0.0.1");
            p.port = 5432;
            p.database = QStringLiteral("demo");
            p.user = QStringLiteral("tester");
        }
        profiles.push_back(std::move(p));
    }

    QueryService service;
    DataGeneratorPane pane(&profiles, {}, service, dir.path(), {}, {}, {});
    pane.resize(1100, 760);
    pane.show();
    QVERIFY(QTest::qWaitForWindowExposed(&pane));

    auto *connSelect = pane.findChild<QComboBox *>(QStringLiteral("dgConnectionSelect"));
    auto *previewEditor = pane.findChild<SqlEditor *>(QStringLiteral("dgPreviewEditor"));
    QVERIFY(connSelect && previewEditor);
    QVERIFY2(connSelect->count() > 30, qPrintable(QString::number(connSelect->count())));

    for (int i = 0; i < connSelect->count(); ++i) {
        connSelect->setCurrentIndex(i);
        QApplication::processEvents();
        QVERIFY2(!previewEditor->toPlainText().trimmed().isEmpty(),
                 qPrintable(connSelect->itemText(i)));
    }

    auto *fieldsTable = pane.findChild<QTableWidget *>(QStringLiteral("dgFieldsTable"));
    QVERIFY(fieldsTable);
    QVERIFY(fieldsTable->rowCount() > 0 && fieldsTable->columnCount() >= 3);
    const QModelIndex comboIdx = fieldsTable->model()->index(0, 2);
    const QString comboText = comboIdx.data(Qt::DisplayRole).toString();
    QVERIFY(!comboText.trimmed().isEmpty());

    QStyleOptionViewItem opt;
    opt.rect = QRect(0, 0, 160, 28);
    opt.state = QStyle::State_Enabled;
    opt.widget = fieldsTable;
    opt.font = fieldsTable->font();
    opt.palette = fieldsTable->palette();

    QImage actual(160, 28, QImage::Format_ARGB32);
    actual.fill(Qt::transparent);
    {
        QPainter pActual(&actual);
        fieldsTable->itemDelegate()->paint(&pActual, opt, comboIdx);
    }

    QStyleOptionViewItem optRef(opt);
    optRef.index = comboIdx;
    optRef.text = comboText;
    optRef.features |= QStyleOptionViewItem::HasDisplay;
    QStyle *style = fieldsTable->style();
    const QRect styleTextRect = style->subElementRect(QStyle::SE_ItemViewItemText, &optRef, fieldsTable);
    optRef.text.clear();
    optRef.features &= ~QStyleOptionViewItem::HasDisplay;

    QImage bgOnly(160, 28, QImage::Format_ARGB32);
    bgOnly.fill(Qt::transparent);
    {
        QPainter pBg(&bgOnly);
        style->drawControl(QStyle::CE_ItemViewItem, &optRef, &pBg, fieldsTable);
    }

    QImage expected(bgOnly);
    {
        QPainter pExpected(&expected);
        const QRect chevronRect(optRef.rect.right() - 18, optRef.rect.top(), 14, optRef.rect.height());
        QRect textRect = styleTextRect.isValid() ? styleTextRect : optRef.rect.adjusted(6, 0, -6, 0);
        if (textRect.left() < optRef.rect.left() + 4)
            textRect.setLeft(optRef.rect.left() + 6);
        textRect.setRight(std::min(textRect.right(), chevronRect.left() - 4));
        pExpected.setFont(optRef.font);
        pExpected.setPen(QColor(quesail::activeThemeSpec().colors.textPrimary));
        const QString elided = QFontMetrics(optRef.font).elidedText(comboText, Qt::ElideRight, textRect.width());
        pExpected.drawText(textRect, Qt::AlignLeft | Qt::AlignVCenter, elided);
    }

    int textDiffFromExpected = 0;
    int textDiffFromBg = 0;
    for (int y = 0; y < 28; ++y) {
        for (int x = 0; x < 134; ++x) {
            if (actual.pixel(x, y) != expected.pixel(x, y))
                ++textDiffFromExpected;
            if (actual.pixel(x, y) != bgOnly.pixel(x, y))
                ++textDiffFromBg;
        }
    }
    int chevronDiffFromBg = 0;
    for (int y = 0; y < 28; ++y) {
        for (int x = 140; x < 158; ++x) {
            if (actual.pixel(x, y) != bgOnly.pixel(x, y))
                ++chevronDiffFromBg;
        }
    }
    QCOMPARE(textDiffFromExpected, 0);
    QVERIFY2(textDiffFromBg > 0, "Expected dropdown text pixels to be painted");
    QVERIFY2(chevronDiffFromBg > 0, "Expected dropdown chevron pixels to be painted");

    auto *dgStatus = pane.findChild<QLabel *>(QStringLiteral("dgStatusLabel"));
    auto *dgOrderHint = pane.findChild<QLabel *>(QStringLiteral("dgRelMultiOrderHint"));
    QVERIFY(dgStatus && dgOrderHint);
    QVERIFY(dgStatus->textInteractionFlags().testFlag(Qt::TextSelectableByMouse));
    QVERIFY(dgOrderHint->textInteractionFlags().testFlag(Qt::TextSelectableByMouse));

    QWidget tipHost;
    quesail::ui::applyTheme(&tipHost, quesail::activeThemeSpec());
    auto *tipLayout = new QVBoxLayout(&tipHost);
    auto *mutedHint = new QLabel(QStringLiteral("提示：演示说明"), &tipHost);
    mutedHint->setObjectName(QStringLiteral("muted"));
    auto *wrappedExplain = new QLabel(QStringLiteral("This is a wrapped explanatory description for users."), &tipHost);
    wrappedExplain->setWordWrap(true);
    auto *linkTip = new QLabel(QStringLiteral("<a href=\"https://example.com\">帮助说明</a>"), &tipHost);
    linkTip->setObjectName(QStringLiteral("helpLinkTip"));
    linkTip->setTextInteractionFlags(Qt::LinksAccessibleByMouse);
    auto *buddyInput = new quesail::ui::TextInput(&tipHost);
    auto *buddyLabel = new QLabel(QStringLiteral("用户名"), &tipHost);
    buddyLabel->setBuddy(buddyInput);
    auto *optOutLabel = new QLabel(QStringLiteral("提示：禁用选中"), &tipHost);
    optOutLabel->setObjectName(QStringLiteral("optOutHint"));
    optOutLabel->setProperty("nonSelectableTip", true);
    tipLayout->addWidget(mutedHint);
    tipLayout->addWidget(wrappedExplain);
    tipLayout->addWidget(linkTip);
    tipLayout->addWidget(buddyLabel);
    tipLayout->addWidget(buddyInput);
    tipLayout->addWidget(optOutLabel);
    tipHost.show();
    QVERIFY(QTest::qWaitForWindowExposed(&tipHost));
    QApplication::processEvents();

    QVERIFY(mutedHint->textInteractionFlags().testFlag(Qt::TextSelectableByMouse));
    QVERIFY(wrappedExplain->textInteractionFlags().testFlag(Qt::TextSelectableByMouse));
    QVERIFY(linkTip->textInteractionFlags().testFlag(Qt::LinksAccessibleByMouse));
    QVERIFY(linkTip->textInteractionFlags().testFlag(Qt::TextSelectableByMouse));
    QVERIFY(!buddyLabel->textInteractionFlags().testFlag(Qt::TextSelectableByMouse));
    QVERIFY(!optOutLabel->textInteractionFlags().testFlag(Qt::TextSelectableByMouse));
}

void UiTest::sqlIdeProblemsRenameAndLintSettings() {
    using namespace quesail;
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    // 1. ApplicationSettings round-trip & bundle export/import
    ApplicationSettings original;
    original.sqlStaticLintEnabled = false;
    original.sqlInlayHintsEnabled = false;
    original.sqlLintDisabledRules = {QStringLiteral("lint.select_star"), QStringLiteral("lint.missing_where")};
    const QString settingsPath = dir.filePath(QStringLiteral("roundtrip-settings.json"));
    saveApplicationSettings(settingsPath, original);
    const ApplicationSettings reloaded = loadApplicationSettings(settingsPath);
    QCOMPARE(reloaded.sqlStaticLintEnabled, false);
    QCOMPARE(reloaded.sqlInlayHintsEnabled, false);
    QCOMPARE(reloaded.sqlLintDisabledRules, original.sqlLintDisabledRules);

    const QByteArray bundle = exportSanitizedSettingsBundle(original);
    ApplicationSettings imported;
    QVERIFY(importSanitizedSettingsBundle(bundle, imported));
    QCOMPARE(imported.sqlStaticLintEnabled, false);
    QCOMPARE(imported.sqlInlayHintsEnabled, false);
    QCOMPARE(imported.sqlLintDisabledRules, original.sqlLintDisabledRules);

    // 2. checkEditorSql honors disabledLintRules
    const QString lintSqlText = QStringLiteral("SELECT * FROM users WHERE name = NULL;");
    const auto fullCheck = checkEditorSql(lintSqlText, DatabaseKind::PostgreSQL, {}, {}, nullptr, {}, false, {}, {}, true, {});
    const auto hasRule = [](const QVector<SqlEditorDiagnostic> &diags, const QString &id) {
        return std::any_of(diags.cbegin(), diags.cend(), [&](const SqlEditorDiagnostic &d) { return d.ruleId == id; });
    };
    QVERIFY(hasRule(fullCheck.diagnostics, QStringLiteral("lint.select_star")));
    QVERIFY(hasRule(fullCheck.diagnostics, QStringLiteral("lint.null_comparison")));

    const auto filteredCheck = checkEditorSql(lintSqlText, DatabaseKind::PostgreSQL, {}, {}, nullptr, {}, false, {}, {}, true,
                                              {QStringLiteral("lint.select_star")});
    QVERIFY(!hasRule(filteredCheck.diagnostics, QStringLiteral("lint.select_star")));
    QVERIFY(hasRule(filteredCheck.diagnostics, QStringLiteral("lint.null_comparison")));

    // 3. MainWindow / QueryPane + SqlProblemsPane + Fix All + atomic symbol rename
    MainWindow window(dir.path());
    window.resize(1100, 760);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));

    auto *pane = window.findChild<QueryPane *>();
    QVERIFY(pane && pane->editor);
    auto *problemsPane = pane->findChild<SqlProblemsPane *>(QStringLiteral("queryProblemsPane"));
    QVERIFY(problemsPane);
    auto *tree = problemsPane->findChild<QTreeWidget *>(QStringLiteral("problemsTree"));
    auto *severityFilter = problemsPane->findChild<QComboBox *>(QStringLiteral("problemsSeverityFilter"));
    auto *fixAllBtn = problemsPane->findChild<QPushButton *>(QStringLiteral("problemsFixAllBtn"));
    QVERIFY(tree && severityFilter && fixAllBtn);

    pane->editor->setDiagnosticContext(DatabaseKind::PostgreSQL);
    const QString fixableSql = QStringLiteral("SELECT id\nFROM users\nWHERE name = NULL\nORDER BY 1;");
    pane->editor->setPlainText(fixableSql);
    QTRY_VERIFY2(tree->topLevelItemCount() >= 2, qPrintable(QString::number(tree->topLevelItemCount())));
    QVERIFY(fixAllBtn->isEnabled());

    // Filter to warning only should filter out info-level ORDER BY ordinal if it's info, and keep warnings; restoring "all" brings all back
    const int totalItems = tree->topLevelItemCount();
    const int warnIdx = severityFilter->findData(QStringLiteral("warning"));
    QVERIFY(warnIdx >= 0);
    severityFilter->setCurrentIndex(warnIdx);
    QApplication::processEvents();
    QVERIFY(tree->topLevelItemCount() <= totalItems);
    severityFilter->setCurrentIndex(severityFilter->findData(QStringLiteral("all")));
    QApplication::processEvents();
    QCOMPARE(tree->topLevelItemCount(), totalItems);

    // Click second problem item -> editor cursor moves to that diagnostic position
    QTreeWidgetItem *secondItem = tree->topLevelItem(1);
    QVERIFY(secondItem);
    const int diagIdx = secondItem->data(0, Qt::UserRole).toInt();
    QVERIFY(diagIdx >= 0 && diagIdx < pane->editor->diagnostics().size());
    const int expectedBegin = pane->editor->diagnostics().at(diagIdx).begin;
    emit tree->itemClicked(secondItem, 0);
    QApplication::processEvents();
    QCOMPARE(pane->editor->textCursor().position(), expectedBegin);

    // Fix All applies multiple non-overlapping quick fixes and reverts in a single undo
    fixAllBtn->click();
    QApplication::processEvents();
    const QString fixedSql = pane->editor->toPlainText();
    QVERIFY2(fixedSql.contains(QLatin1String("IS NULL")) && fixedSql.contains(QLatin1String("ORDER BY id")),
             qPrintable(fixedSql));
    pane->editor->undo();
    QCOMPARE(pane->editor->toPlainText(), fixableSql);

    // Disabled lint rule suppression inside editor diagnostics controller
    pane->editor->setDisabledLintRules({QStringLiteral("lint.null_comparison")});
    QTRY_VERIFY(!hasRule(pane->editor->diagnostics(), QStringLiteral("lint.null_comparison")));
    pane->editor->setDisabledLintRules({});

    // Inlay hints appear for expandable SELECT * and clear when toggled off
    pane->editor->setPlainText(QStringLiteral("WITH src AS (SELECT 1 AS a, 2 AS b) SELECT * FROM src;"));
    QTRY_VERIFY(!pane->editor->inlayHints().isEmpty());
    pane->editor->setInlayHintsEnabled(false);
    QVERIFY(pane->editor->inlayHints().isEmpty());
    pane->editor->setInlayHintsEnabled(true);
    QTRY_VERIFY(!pane->editor->inlayHints().isEmpty());

    // Unified symbol rename across CTE occurrences with atomic undo
    const QString cteSql = QStringLiteral("WITH active_users AS (SELECT id FROM users) SELECT id FROM active_users;");
    pane->editor->setPlainText(cteSql);
    QTextCursor tc = pane->editor->textCursor();
    tc.setPosition(6); // inside "active_users"
    pane->editor->setTextCursor(tc);
    QVERIFY(pane->editor->renameSymbolAtCursor(QStringLiteral("enabled_users")));
    QCOMPARE(pane->editor->toPlainText(),
             QStringLiteral("WITH enabled_users AS (SELECT id FROM users) SELECT id FROM enabled_users;"));
    pane->editor->undo();
    QCOMPARE(pane->editor->toPlainText(), cteSql);
}
#include "qt_test_shard.hpp"
QUESAIL_SHARDED_QTEST_MAIN(UiTest)
