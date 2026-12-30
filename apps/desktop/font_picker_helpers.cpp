// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "font_picker_helpers.hpp"

#include "select.hpp"
#include "theme_style.hpp"
#include "quesail/i18n.hpp"

#include <QFontDatabase>
#include <QMutex>
#include <QMutexLocker>
#include <QSet>
#include <QSignalBlocker>

namespace quesail::ui {
namespace {

QMutex &editorFontMutex() {
    static QMutex mutex;
    return mutex;
}

QString &activeEditorFontFamilyStorage() {
    static QString family;
    return family;
}

int &activeEditorFontSizeStorage() {
    static int sizePt = 12;
    return sizePt;
}

bool dbIsFixedPitch(const QString &family) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    return QFontDatabase::isFixedPitch(family);
#else
    return QFontDatabase().isFixedPitch(family);
#endif
}

QString matchInstalledFamily(const QStringList &installed, const QString &candidate) {
    if (candidate.isEmpty())
        return {};
    for (const QString &fam : installed) {
        if (fam.compare(candidate, Qt::CaseInsensitive) == 0)
            return fam;
    }
    return {};
}

QFont makePreviewFont(const QString &family, int pointSize, bool monospace) {
    QFont f;
    f.setFamily(family);
    if (monospace) {
        f.setStyleHint(QFont::Monospace);
        f.setFixedPitch(true);
    }
    f.setPointSize(pointSize);
    return f;
}

} // namespace

QStringList curatedMonospaceFontFamilies() {
    static const QStringList kFamilies = {
        QStringLiteral("JetBrains Mono"),
        QStringLiteral("Fira Code"),
        QStringLiteral("Cascadia Code"),
        QStringLiteral("Cascadia Mono"),
        QStringLiteral("Source Code Pro"),
        QStringLiteral("Sarasa Mono SC"),
        QStringLiteral("Sarasa Term SC"),
        QStringLiteral("Maple Mono"),
        QStringLiteral("Maple Mono NF CN"),
        QStringLiteral("SF Mono"),
        QStringLiteral("Menlo"),
        QStringLiteral("Consolas"),
        QStringLiteral("Monaco"),
        QStringLiteral("IBM Plex Mono"),
        QStringLiteral("Roboto Mono"),
        QStringLiteral("Hack"),
        QStringLiteral("Inconsolata"),
        QStringLiteral("Ubuntu Mono"),
        QStringLiteral("DejaVu Sans Mono"),
        QStringLiteral("Liberation Mono"),
        QStringLiteral("Noto Sans Mono"),
        QStringLiteral("PT Mono"),
        QStringLiteral("Andale Mono"),
        QStringLiteral("Courier New"),
        QStringLiteral("Courier"),
    };
    return kFamilies;
}

bool isMonospaceFontFamily(const QString &family) {
    const QString trimmed = family.trimmed();
    if (trimmed.isEmpty())
        return false;
    if (dbIsFixedPitch(trimmed))
        return true;
    for (const QString &curated : curatedMonospaceFontFamilies()) {
        if (curated.compare(trimmed, Qt::CaseInsensitive) == 0)
            return true;
    }
    return false;
}

QStringList availableMonospaceFontFamilies(bool forceRefresh) {
    static QStringList cached;
    if (!forceRefresh && !cached.isEmpty())
        return cached;
    const QStringList all = cachedSystemFontFamilies(forceRefresh);
    QStringList out;
    QSet<QString> seenLower;

    for (const QString &curated : curatedMonospaceFontFamilies()) {
        const QString matched = matchInstalledFamily(all, curated);
        if (matched.isEmpty())
            continue;
        const QString key = matched.toLower();
        if (!seenLower.contains(key)) {
            seenLower.insert(key);
            out.append(matched);
        }
    }
    for (const QString &fam : all) {
        if (fam.isEmpty() || fam.startsWith(QLatin1Char('.')))
            continue;
        const QString key = fam.toLower();
        if (seenLower.contains(key))
            continue;
        if (dbIsFixedPitch(fam)) {
            seenLower.insert(key);
            out.append(fam);
        }
    }
    cached = out;
    return cached;
}

void setActiveEditorFont(const QString &family, int sizePt) {
    QMutexLocker locker(&editorFontMutex());
    activeEditorFontFamilyStorage() = family.trimmed();
    activeEditorFontSizeStorage() = qBound(8, sizePt, 24);
}

QString currentEditorFontFamily() {
    QMutexLocker locker(&editorFontMutex());
    return activeEditorFontFamilyStorage();
}

int currentEditorFontSizePt() {
    QMutexLocker locker(&editorFontMutex());
    return activeEditorFontSizeStorage();
}

QFont resolveEditorSqlFont(const QString &family, int size) {
    QString requested = family.trimmed();
    if (requested.isEmpty())
        requested = currentEditorFontFamily();
    if (requested.isEmpty()) {
        // Fast path: avoid scanning QFontDatabase::families() (~50 ms) during startup.
        const QFont sysFixed = QFontDatabase::systemFont(QFontDatabase::FixedFont);
        QStringList chain;
        if (!sysFixed.family().isEmpty())
            chain.append(sysFixed.family());
#ifdef Q_OS_MACOS
        for (const QString &f : QStringList{QStringLiteral("Menlo"), QStringLiteral("PingFang SC")})
            if (!chain.contains(f, Qt::CaseInsensitive))
                chain.append(f);
#elif defined(Q_OS_WIN)
        for (const QString &f : QStringList{QStringLiteral("Consolas"), QStringLiteral("Microsoft YaHei")})
            if (!chain.contains(f, Qt::CaseInsensitive))
                chain.append(f);
#else
        for (const QString &f : QStringList{QStringLiteral("DejaVu Sans Mono"), QStringLiteral("Noto Sans CJK SC")})
            if (!chain.contains(f, Qt::CaseInsensitive))
                chain.append(f);
#endif
        QFont font = sysFixed;
        if (!chain.isEmpty()) {
            font.setFamilies(chain);
            font.setFamily(chain.first());
        }
        font.setStyleHint(QFont::Monospace);
        font.setFixedPitch(true);
        font.setPointSize(qBound(8, size > 0 ? size : currentEditorFontSizePt(), 24));
        return font;
    }

    const QStringList all = cachedSystemFontFamilies();
    const QString matchedRequested = matchInstalledFamily(all, requested);
    const QString effectiveFamily = !matchedRequested.isEmpty() ? matchedRequested : requested;

    QStringList chain;
    QSet<QString> seenLower;
    auto pushUnique = [&](const QString &fam) {
        const QString trimmed = fam.trimmed();
        if (trimmed.isEmpty())
            return;
        const QString key = trimmed.toLower();
        if (!seenLower.contains(key)) {
            seenLower.insert(key);
            chain.append(trimmed);
        }
    };

    if (!effectiveFamily.isEmpty())
        pushUnique(effectiveFamily);

    static const QStringList kDefaultMonoOrder = {
        QStringLiteral("JetBrains Mono"),
        QStringLiteral("Fira Code"),
        QStringLiteral("Cascadia Code"),
        QStringLiteral("Source Code Pro"),
        QStringLiteral("SF Mono"),
        QStringLiteral("Menlo"),
        QStringLiteral("Consolas"),
        QStringLiteral("Monaco"),
        QStringLiteral("DejaVu Sans Mono"),
        QStringLiteral("Liberation Mono"),
        QStringLiteral("Courier New"),
    };
    for (const QString &cand : kDefaultMonoOrder) {
        const QString matched = matchInstalledFamily(all, cand);
        if (!matched.isEmpty())
            pushUnique(matched);
    }

    const QFont sysFixed = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    if (!sysFixed.family().isEmpty())
        pushUnique(sysFixed.family());

    for (const QString &cjk : {QStringLiteral("LXGW Neo XiHei"),
                               QStringLiteral("PingFang SC"),
                               QStringLiteral("Microsoft YaHei"),
                               QStringLiteral("Noto Sans CJK SC")}) {
        const QString matched = matchInstalledFamily(all, cjk);
        if (!matched.isEmpty())
            pushUnique(matched);
    }

    QFont font = sysFixed;
    if (!chain.isEmpty()) {
        font.setFamilies(chain);
        font.setFamily(chain.first());
    }
    font.setStyleHint(QFont::Monospace);
    font.setFixedPitch(effectiveFamily.isEmpty() || isMonospaceFontFamily(effectiveFamily));
    font.setPointSize(qBound(8, size, 24));
    return font;
}

void populateFontSelect(Select *combo, FontPickerKind kind,
                        const QString &selectedFamily,
                        bool forceRefresh) {
    if (!combo)
        return;
    const QSignalBlocker blocker(combo);
    combo->setSearchMode(Select::SearchMode::Always);
    const QString target = selectedFamily.trimmed();
    const int previewPt = qMax(10, combo->font().pointSize() > 0 ? combo->font().pointSize() : 12);

    if (forceRefresh || combo->count() <= 1) {
        combo->clear();
        QSet<QString> seenLower;
        auto addFontItem = [&](const QString &label, const QString &fam, const QFont &previewFont) {
            combo->addItem(label, fam);
            const int row = combo->count() - 1;
            combo->setItemData(row, previewFont, Qt::FontRole);
            if (!fam.isEmpty())
                seenLower.insert(fam.toLower());
        };

        const QStringList allFamilies = cachedSystemFontFamilies(forceRefresh);
        const QStringList bundled = bundledUiFontFamilies();

        if (kind == FontPickerKind::Editor) {
            addFontItem(quesail::trText(QStringLiteral("默认等宽字体（推荐）")), QString{},
                        resolveEditorSqlFont({}, previewPt));
            for (const QString &fam : availableMonospaceFontFamilies(forceRefresh)) {
                if (!fam.isEmpty() && !seenLower.contains(fam.toLower())) {
                    addFontItem(quesail::trText(QStringLiteral("%1（等宽）")).arg(fam), fam,
                                makePreviewFont(fam, previewPt, true));
                }
            }
            for (const QString &fam : bundled) {
                if (!fam.isEmpty() && !seenLower.contains(fam.toLower())) {
                    addFontItem(quesail::trText(QStringLiteral("%1（内置）")).arg(fam), fam,
                                makePreviewFont(fam, previewPt, false));
                }
            }
            for (const QString &fam : allFamilies) {
                if (!fam.isEmpty() && !seenLower.contains(fam.toLower())) {
                    combo->addItem(fam, fam);
                    seenLower.insert(fam.toLower());
                }
            }
        } else {
            addFontItem(quesail::trText(QStringLiteral("系统默认（推荐）")), QString{}, combo->font());
            for (const QString &fam : bundled) {
                if (!fam.isEmpty() && !seenLower.contains(fam.toLower())) {
                    addFontItem(quesail::trText(QStringLiteral("%1（内置）")).arg(fam), fam,
                                makePreviewFont(fam, previewPt, false));
                }
            }
            for (const QString &curated : curatedMonospaceFontFamilies()) {
                const QString fam = matchInstalledFamily(allFamilies, curated);
                if (!fam.isEmpty() && !seenLower.contains(fam.toLower())) {
                    addFontItem(quesail::trText(QStringLiteral("%1（等宽）")).arg(fam), fam,
                                makePreviewFont(fam, previewPt, true));
                }
            }
            for (const QString &fam : allFamilies) {
                if (!fam.isEmpty() && !seenLower.contains(fam.toLower())) {
                    combo->addItem(fam, fam);
                    seenLower.insert(fam.toLower());
                }
            }
        }
    }

    int idx = target.isEmpty() ? 0 : combo->findData(target);
    if (idx < 0 && !target.isEmpty()) {
        combo->addItem(quesail::trText(QStringLiteral("%1（当前系统未安装）")).arg(target), target);
        idx = combo->count() - 1;
    }
    if (idx >= 0)
        combo->setCurrentIndex(idx);
}

} // namespace quesail::ui
