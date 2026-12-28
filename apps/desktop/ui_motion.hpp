#pragma once

#include <functional>

class QSplitter;
class QWidget;

namespace quesail::ui {

bool prefersReducedMotion();

void animateSplitterPane(QSplitter *splitter, int paneIndex, bool show, int targetSize,
                         std::function<void()> onFinished = {}, bool forceAnimate = false);

void animateCollapsibleWidget(QWidget *widget, bool show, int durationMs = 110,
                              std::function<void()> onFinished = {}, bool forceAnimate = false);

} // namespace quesail::ui
