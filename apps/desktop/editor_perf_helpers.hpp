#pragma once

class QPlainTextEdit;
class QSyntaxHighlighter;

namespace quesail::ui {

void scheduleViewportFirstRehighlight(QPlainTextEdit *editor, QSyntaxHighlighter *highlighter,
                                      int immediateMargin = 40, int chunkSize = 120);

} // namespace quesail::ui
