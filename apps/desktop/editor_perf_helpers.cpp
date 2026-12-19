#include "editor_perf_helpers.hpp"

#include <QPlainTextEdit>
#include <QPointer>
#include <QSyntaxHighlighter>
#include <QTextBlock>
#include <QTextDocument>
#include <QTimer>
#include <algorithm>

namespace quesail::ui {

namespace {
class ViewportFirstRehighlighter final : public QObject {
public:
    explicit ViewportFirstRehighlighter(QPlainTextEdit *editor)
        : QObject(editor), editor_(editor) {
        timer_.setSingleShot(true);
        timer_.setInterval(0);
        connect(&timer_, &QTimer::timeout, this, [this] { step(); });
    }

    void start(QSyntaxHighlighter *highlighter, int immediateMargin, int chunkSize) {
        if (editor_.isNull() || !highlighter || !editor_->document())
            return;
        ++generation_;
        highlighter_ = highlighter;
        chunkSize_ = std::max(16, chunkSize);
        auto *doc = editor_->document();
        const int blockCount = doc->blockCount();
        if (blockCount <= 0)
            return;

        const int vpHeight = editor_->viewport() ? editor_->viewport()->height() : 600;
        const int firstVis = std::max(0, editor_->cursorForPosition(QPoint(0, 0)).blockNumber());
        const int lastVis = std::max(firstVis, editor_->cursorForPosition(QPoint(0, std::max(0, vpHeight))).blockNumber());
        skipStart_ = std::max(0, firstVis - std::max(0, immediateMargin));
        skipEnd_ = std::min(blockCount - 1, lastVis + std::max(0, immediateMargin));

        for (QTextBlock block = doc->findBlockByNumber(skipStart_);
             block.isValid() && block.blockNumber() <= skipEnd_;
             block = block.next()) {
            highlighter->rehighlightBlock(block);
        }
        nextBlock_ = 0;
        if (skipStart_ > 0 || skipEnd_ < blockCount - 1)
            timer_.start();
    }

private:
    void step() {
        if (editor_.isNull() || highlighter_.isNull() || !editor_->document())
            return;
        auto *doc = editor_->document();
        const int total = doc->blockCount();
        const quint64 gen = generation_;
        int processed = 0;
        while (nextBlock_ < total && processed < chunkSize_) {
            if (nextBlock_ >= skipStart_ && nextBlock_ <= skipEnd_) {
                nextBlock_ = skipEnd_ + 1;
                continue;
            }
            const QTextBlock block = doc->findBlockByNumber(nextBlock_);
            ++nextBlock_;
            if (!block.isValid())
                break;
            highlighter_->rehighlightBlock(block);
            if (generation_ != gen)
                return;
            ++processed;
        }
        if (nextBlock_ < total)
            timer_.start();
    }

    QPointer<QPlainTextEdit> editor_;
    QPointer<QSyntaxHighlighter> highlighter_;
    QTimer timer_;
    int skipStart_ = 0;
    int skipEnd_ = 0;
    int nextBlock_ = 0;
    int chunkSize_ = 120;
    quint64 generation_ = 0;
};
} // namespace

void scheduleViewportFirstRehighlight(QPlainTextEdit *editor, QSyntaxHighlighter *highlighter,
                                      int immediateMargin, int chunkSize) {
    if (!editor || !highlighter || !editor->document())
        return;
    const QString name = QStringLiteral("_quesailViewportRehighlighter");
    auto *controller = static_cast<ViewportFirstRehighlighter *>(
        editor->findChild<QObject *>(name, Qt::FindDirectChildrenOnly));
    if (!controller) {
        controller = new ViewportFirstRehighlighter(editor);
        controller->setObjectName(name);
    }
    controller->start(highlighter, immediateMargin, chunkSize);
}

} // namespace quesail::ui
