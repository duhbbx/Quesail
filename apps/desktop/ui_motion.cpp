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
    for (int i = 0; i < splitter->count(); ++i) {
        if (i == paneIndex)
            continue;
        if (QWidget *w = splitter->widget(i); w && w->isVisible())
            return i;
    }
    return (paneIndex == 0 && splitter->count() > 1) ? 1 : 0;
}

void applyFinalSplitterState(QSplitter *splitter, int paneIndex, bool show, int targetSize) {
    if (!splitter || paneIndex < 0 || paneIndex >= splitter->count())
        return;
    QWidget *pane = splitter->widget(paneIndex);
    if (!pane)
        return;
    QList<int> sizes = splitter->sizes();
    if (sizes.size() != splitter->count())
        return;
    const int sibling = balanceSiblingIndex(splitter, paneIndex);
    const int total = std::max(targetSize, splitter->orientation() == Qt::Horizontal ? splitter->width() : splitter->height());
    if (!show) {
        pane->hide();
        sizes[paneIndex] = 0;
        if (sibling >= 0 && sibling < sizes.size())
            sizes[sibling] = std::max(sizes[sibling], total);
        splitter->setSizes(sizes);
        return;
    }
    pane->show();
    const int clamped = std::max(64, targetSize);
    sizes[paneIndex] = clamped;
    if (sibling >= 0 && sibling < sizes.size()) {
        int otherSum = 0;
        for (int i = 0; i < sizes.size(); ++i)
            if (i != paneIndex && i != sibling)
                otherSum += sizes[i];
        sizes[sibling] = std::max(120, total - clamped - otherSum);
    }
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
    const int combined = std::max(0, baseSizes[paneIndex] + baseSizes[sibling]);

    QObject::connect(anim, &QVariantAnimation::valueChanged, splitter,
                     [splitterGuard, paneIndex, sibling, baseSizes, combined](const QVariant &v) {
                         if (splitterGuard.isNull())
                             return;
                         QList<int> next = baseSizes;
                         if (next.size() != splitterGuard->count())
                             return;
                         const int val = std::max(0, v.toInt());
                         next[paneIndex] = val;
                         next[sibling] = std::max(80, combined - val);
                         splitterGuard->setSizes(next);
                     });
    QObject::connect(anim, &QVariantAnimation::finished, splitter,
                     [splitterGuard, key, paneIndex, show, desiredSize, onFinished = std::move(onFinished)]() mutable {
                         activeAnimations().remove(key);
                         if (!splitterGuard.isNull())
                             applyFinalSplitterState(splitterGuard.data(), paneIndex, show, desiredSize);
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
