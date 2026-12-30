#include "ui_motion.hpp"

#include <QEasingCurve>
#include <QGuiApplication>
#include <QHash>
#include <QPair>
#include <QPointer>
#include <QSplitter>
#include <QVariantAnimation>
#include <QWidget>
#include <algorithm>

namespace quesail::ui {

namespace {
QHash<QPair<QObject *, int>, QPointer<QVariantAnimation>> &activeAnimations() {
    static QHash<QPair<QObject *, int>, QPointer<QVariantAnimation>> map;
    return map;
}

QHash<QObject *, QPointer<QVariantAnimation>> &activeHeightAnimations() {
    static QHash<QObject *, QPointer<QVariantAnimation>> map;
    return map;
}

int balanceSiblingIndex(QSplitter *splitter, int paneIndex) {
    if (!splitter)
        return -1;
    const QList<int> sizes = splitter->sizes();
    const bool horizontal = splitter->orientation() == Qt::Horizontal;
    int bestIndex = -1;
    int bestStretch = -1;
    int bestSize = -1;
    for (int i = 0; i < splitter->count(); ++i) {
        if (i == paneIndex)
            continue;
        QWidget *w = splitter->widget(i);
        if (!w || !w->isVisible())
            continue;
        const int stretch = horizontal ? w->sizePolicy().horizontalStretch()
                                       : w->sizePolicy().verticalStretch();
        const int size = i < int(sizes.size()) ? std::max(0, sizes[i]) : 0;
        if (stretch > bestStretch || (stretch == bestStretch && size > bestSize)) {
            bestIndex = i;
            bestStretch = stretch;
            bestSize = size;
        }
    }
    if (bestIndex >= 0)
        return bestIndex;
    return (paneIndex == 0 && splitter->count() > 1) ? 1 : 0;
}

void applyFinalSplitterState(QSplitter *splitter, int paneIndex, bool show, int targetSize,
                             const QList<int> *preservedSizes = nullptr) {
    if (!splitter || paneIndex < 0 || paneIndex >= splitter->count())
        return;
    QWidget *pane = splitter->widget(paneIndex);
    if (!pane)
        return;
    QList<int> sizes = splitter->sizes();
    if (int(sizes.size()) != splitter->count())
        return;
    const int sibling = balanceSiblingIndex(splitter, paneIndex);
    if (preservedSizes && int(preservedSizes->size()) == int(sizes.size())) {
        for (int i = 0; i < int(sizes.size()); ++i) {
            if (i != paneIndex && i != sibling)
                sizes[i] = (*preservedSizes)[i];
        }
    }
    const bool horizontal = splitter->orientation() == Qt::Horizontal;
    const int total = std::max(targetSize, horizontal ? splitter->width() : splitter->height());
    auto countVisible = [splitter] {
        int n = 0;
        for (int i = 0; i < splitter->count(); ++i) {
            if (QWidget *w = splitter->widget(i); w && !w->isHidden())
                ++n;
        }
        return n;
    };
    if (!show) {
        const int released = std::max(0, sizes[paneIndex]);
        pane->hide();
        sizes[paneIndex] = 0;
        int otherSum = 0;
        for (int i = 0; i < int(sizes.size()); ++i) {
            if (i != paneIndex && i != sibling)
                otherSum += std::max(0, sizes[i]);
        }
        const int handleTotal = splitter->handleWidth() * std::max(0, countVisible() - 1);
        const int available = std::max(0, total - handleTotal);
        if (sibling >= 0 && sibling < int(sizes.size()))
            sizes[sibling] = std::max(sizes[sibling] + released, std::max(120, available - otherSum));
        splitter->setSizes(sizes);
        return;
    }
    pane->show();
    int otherSum = 0;
    for (int i = 0; i < int(sizes.size()); ++i) {
        if (i != paneIndex && i != sibling)
            otherSum += std::max(0, sizes[i]);
    }
    const int handleTotal = splitter->handleWidth() * std::max(0, countVisible() - 1);
    const int available = std::max(0, total - handleTotal);
    const int paneMin = std::max(horizontal ? pane->minimumWidth() : pane->minimumHeight(),
                                 horizontal ? pane->minimumSizeHint().width() : pane->minimumSizeHint().height());
    int siblingMin = 120;
    if (sibling >= 0) {
        if (QWidget *sw = splitter->widget(sibling)) {
            siblingMin = std::max({siblingMin,
                                   horizontal ? sw->minimumWidth() : sw->minimumHeight(),
                                   horizontal ? sw->minimumSizeHint().width() : sw->minimumSizeHint().height()});
        }
    }
    const int maxForPane = std::max(paneMin, available - otherSum - siblingMin);
    const int clamped = std::max(paneMin, std::min(std::max(64, targetSize), maxForPane));
    sizes[paneIndex] = clamped;
    if (sibling >= 0 && sibling < int(sizes.size()))
        sizes[sibling] = std::max(siblingMin, available - clamped - otherSum);
    splitter->setSizes(sizes);
}
} // namespace

bool prefersReducedMotion() {
    if (qEnvironmentVariableIntValue("QUESAIL_REDUCE_MOTION") != 0)
        return true;
    const QString platform = QGuiApplication::platformName();
    return platform == QLatin1String("offscreen") || platform == QLatin1String("minimal");
}

void animateSplitterPane(QSplitter *splitter, int paneIndex, bool show, int targetSize,
                         std::function<void()> onFinished, bool forceAnimate) {
    if (!splitter || paneIndex < 0 || paneIndex >= splitter->count()) {
        if (onFinished)
            onFinished();
        return;
    }
    QWidget *pane = splitter->widget(paneIndex);
    if (!pane) {
        if (onFinished)
            onFinished();
        return;
    }

    const auto key = qMakePair(static_cast<QObject *>(splitter), paneIndex);
    auto &map = activeAnimations();
    if (auto existing = map.take(key); existing && existing->state() == QAbstractAnimation::Running) {
        existing->stop();
        existing->deleteLater();
    }

    const int desiredSize = std::max(64, targetSize);
    const QList<int> curSizes = splitter->sizes();
    if (paneIndex < int(curSizes.size())) {
        if ((show && !pane->isHidden() && curSizes[paneIndex] >= 64) || (!show && pane->isHidden())) {
            if (onFinished)
                onFinished();
            return;
        }
    }
    if ((prefersReducedMotion() && !forceAnimate) || !splitter->isVisible()) {
        applyFinalSplitterState(splitter, paneIndex, show, desiredSize);
        if (onFinished)
            onFinished();
        return;
    }

    const QList<int> startSizes = splitter->sizes();
    const int sibling = balanceSiblingIndex(splitter, paneIndex);
    if (sibling < 0 || startSizes.size() != splitter->count()) {
        applyFinalSplitterState(splitter, paneIndex, show, desiredSize);
        if (onFinished)
            onFinished();
        return;
    }

    const bool horizontal = splitter->orientation() == Qt::Horizontal;
    const int paneMin = std::max(horizontal ? pane->minimumWidth() : pane->minimumHeight(),
                                 horizontal ? pane->minimumSizeHint().width() : pane->minimumSizeHint().height());
    int siblingMin = 80;
    if (sibling >= 0) {
        if (QWidget *sw = splitter->widget(sibling)) {
            siblingMin = std::max({siblingMin,
                                   horizontal ? sw->minimumWidth() : sw->minimumHeight(),
                                   horizontal ? sw->minimumSizeHint().width() : sw->minimumSizeHint().height()});
        }
    }
    const int handleDelta = (show && !pane->isVisible()) ? splitter->handleWidth() : 0;
    const int startPaneSize = pane->isVisible() ? std::max(0, startSizes[paneIndex]) : 0;
    const int endPaneSize = show ? desiredSize : 0;
    if (show)
        pane->show();

    auto *anim = new QVariantAnimation(splitter);
    anim->setDuration(115);
    anim->setStartValue(startPaneSize);
    anim->setEndValue(endPaneSize);
    anim->setEasingCurve(QEasingCurve::OutQuint);
    const QPointer<QSplitter> splitterGuard(splitter);
    const QList<int> baseSizes = startSizes;
    const int combined = std::max(0, baseSizes[paneIndex] + baseSizes[sibling] - handleDelta);

    QObject::connect(anim, &QVariantAnimation::valueChanged, splitter,
                     [splitterGuard, paneIndex, sibling, baseSizes, combined, show, paneMin, siblingMin](const QVariant &v) {
                         if (splitterGuard.isNull())
                             return;
                         QList<int> next = baseSizes;
                         if (int(next.size()) != splitterGuard->count())
                             return;
                         const int val = std::max(0, v.toInt());
                         const int maxAnimPane = std::max(paneMin, combined - siblingMin);
                         const int effectiveVal = std::min(maxAnimPane, (val > 0) ? std::max(val, paneMin) : (show ? paneMin : 0));
                         next[paneIndex] = effectiveVal;
                         next[sibling] = std::max(siblingMin, combined - effectiveVal);
                         splitterGuard->setSizes(next);
                     });
    QObject::connect(anim, &QVariantAnimation::finished, splitter,
                     [splitterGuard, key, paneIndex, show, desiredSize, baseSizes,
                      onFinished = std::move(onFinished)]() mutable {
                         activeAnimations().remove(key);
                         if (!splitterGuard.isNull())
                             applyFinalSplitterState(splitterGuard.data(), paneIndex, show, desiredSize, &baseSizes);
                         if (onFinished)
                             onFinished();
                     });
    map.insert(key, anim);
    anim->start(QAbstractAnimation::DeleteWhenStopped);
}

void animateCollapsibleWidget(QWidget *widget, bool show, int durationMs,
                              std::function<void()> onFinished, bool forceAnimate) {
    if (!widget) {
        if (onFinished)
            onFinished();
        return;
    }

    auto &map = activeHeightAnimations();
    if (auto existing = map.take(widget); existing && existing->state() == QAbstractAnimation::Running) {
        existing->stop();
        existing->deleteLater();
    }

    const QWidget *parent = widget->parentWidget();
    if ((prefersReducedMotion() && !forceAnimate) || !parent || !parent->isVisible()) {
        widget->setMaximumHeight(QWIDGETSIZE_MAX);
        widget->setVisible(show);
        if (onFinished)
            onFinished();
        return;
    }

    if (!show && !widget->isVisible()) {
        widget->setMaximumHeight(QWIDGETSIZE_MAX);
        if (onFinished)
            onFinished();
        return;
    }

    int startH = 0;
    int endH = 0;
    if (show) {
        widget->setMaximumHeight(QWIDGETSIZE_MAX);
        endH = std::max(1, widget->sizeHint().height());
        startH = widget->isVisible() ? std::max(0, widget->height()) : 0;
        widget->setMaximumHeight(startH);
        widget->show();
    } else {
        startH = std::max(0, widget->height());
        endH = 0;
    }

    auto *anim = new QVariantAnimation(widget);
    anim->setDuration(std::max(40, durationMs));
    anim->setStartValue(startH);
    anim->setEndValue(endH);
    anim->setEasingCurve(QEasingCurve::OutQuint);
    const QPointer<QWidget> guard(widget);
    QObject::connect(anim, &QVariantAnimation::valueChanged, widget, [guard](const QVariant &v) {
        if (guard.isNull())
            return;
        guard->setMaximumHeight(std::max(0, v.toInt()));
    });
    QObject::connect(anim, &QVariantAnimation::finished, widget,
                     [guard, show, onFinished = std::move(onFinished)]() mutable {
                         if (!guard.isNull()) {
                             activeHeightAnimations().remove(guard.data());
                             if (!show)
                                 guard->hide();
                             guard->setMaximumHeight(QWIDGETSIZE_MAX);
                         }
                         if (onFinished)
                             onFinished();
                     });
    map.insert(widget, anim);
    anim->start(QAbstractAnimation::DeleteWhenStopped);
}

} // namespace quesail::ui
