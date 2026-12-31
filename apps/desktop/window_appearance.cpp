#include "theme_style.hpp"
#include "quesail/i18n.hpp"

#include <QApplication>
#include <QColor>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFontDatabase>
#include <QMutex>
#include <QMutexLocker>
#include <QSet>
#include <QWidget>
#include <QCoreApplication>

#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace quesail::ui {
namespace {

QMutex &uiFontMutex() {
    static QMutex mutex;
    return mutex;
}

QString &activeUiFontFamilyStorage() {
    static QString family;
    return family;
}

int &activeUiFontSizeStorage() {
    static int sizePx = 12;
    return sizePx;
}

QStringList &bundledFamiliesStorage() {
    static QStringList families;
    return families;
}

QSet<QString> &loadedFontFilesStorage() {
    static QSet<QString> files;
    return files;
}

QString sanitizeFontToken(const QString &raw) {
    QString cleaned;
    cleaned.reserve(raw.size());
    for (const QChar ch : raw.trimmed()) {
        if (ch == QLatin1Char('"') || ch == QLatin1Char('\'') || ch == QLatin1Char(';') ||
            ch == QLatin1Char('%') || ch == QLatin1Char('\r') || ch == QLatin1Char('\n')) {
            continue;
        }
        cleaned.append(ch);
    }
    return cleaned.trimmed();
}

void registerFontPathLocked(const QString &path, bool trackAsBundled) {
    if (path.isEmpty() || loadedFontFilesStorage().contains(path))
        return;
    const int id = QFontDatabase::addApplicationFont(path);
    if (id < 0)
        return;
    loadedFontFilesStorage().insert(path);
    const QStringList added = QFontDatabase::applicationFontFamilies(id);
    if (trackAsBundled) {
        for (const QString &fam : added) {
            if (!fam.isEmpty() && !bundledFamiliesStorage().contains(fam))
                bundledFamiliesStorage().append(fam);
        }
    }
}

bool isValidFontsDir(const QDir &dir) {
    return dir.exists() &&
           (QFileInfo::exists(dir.filePath(QStringLiteral("Inter-Regular.ttf"))) ||
            QFileInfo::exists(dir.filePath(QStringLiteral("LXGWNeoXiHei.ttf"))));
}

QString resolveBuiltinFontsDirectory() {
    const QString envDir = qEnvironmentVariable("QUESAIL_FONTS_DIR").trimmed();
    if (!envDir.isEmpty()) {
        const QDir candidate(envDir);
        if (isValidFontsDir(candidate))
            return candidate.absolutePath();
    }

    if (QCoreApplication::instance() != nullptr) {
        const QDir appDir(QCoreApplication::applicationDirPath());
        const QStringList relCandidates{
            QStringLiteral("../Resources/fonts"),
            QStringLiteral("fonts"),
            QStringLiteral("../fonts"),
            QStringLiteral("../share/quesail/fonts"),
        };
        for (const QString &rel : relCandidates) {
            const QDir candidate(QDir::cleanPath(appDir.filePath(rel)));
            if (isValidFontsDir(candidate))
                return candidate.absolutePath();
        }
    }

#ifdef QUESAIL_BUILD_FONTS_DIR
    {
        const QDir buildDir(QString::fromUtf8(QUESAIL_BUILD_FONTS_DIR));
        if (isValidFontsDir(buildDir))
            return buildDir.absolutePath();
    }
#endif

#ifdef QUESAIL_SOURCE_FONTS_DIR
    {
        const QDir srcDir(QString::fromUtf8(QUESAIL_SOURCE_FONTS_DIR));
        if (isValidFontsDir(srcDir))
            return srcDir.absolutePath();
    }
#endif

    return {};
}

} // namespace

QStringList registerBundledAndCustomUiFonts(const QString &dataDirectory) {
    QMutexLocker locker(&uiFontMutex());

    const QString builtinDir = resolveBuiltinFontsDirectory();
    if (!builtinDir.isEmpty()) {
        const QDir dir(builtinDir);
        for (const QString &fileName : QStringList{QStringLiteral("Inter-Regular.ttf"),
                                                   QStringLiteral("Inter-SemiBold.ttf"),
                                                   QStringLiteral("LXGWNeoXiHei.ttf")}) {
            registerFontPathLocked(dir.filePath(fileName), true);
        }
    }

    const QString trimmedDir = dataDirectory.trimmed();
    if (!trimmedDir.isEmpty()) {
        const QDir fontDir(QDir(trimmedDir).filePath(QStringLiteral("fonts")));
        if (fontDir.exists()) {
            const QFileInfoList files = fontDir.entryInfoList(
                {QStringLiteral("*.ttf"), QStringLiteral("*.otf"), QStringLiteral("*.ttc")},
                QDir::Files | QDir::Readable, QDir::Name);
            for (const QFileInfo &fi : files)
                registerFontPathLocked(fi.absoluteFilePath(), false);
        }
    }
    return bundledFamiliesStorage();
}

QStringList bundledUiFontFamilies() {
    registerBundledAndCustomUiFonts();
    QMutexLocker locker(&uiFontMutex());
    return bundledFamiliesStorage();
}

QString importCustomUiFontFile(const QString &sourcePath, const QString &dataDirectory, QString *error) {
    if (error)
        error->clear();
    const QFileInfo src(sourcePath.trimmed());
    const QString ext = src.suffix().toLower();
    if (!src.exists() || !src.isFile() ||
        (ext != QLatin1String("ttf") && ext != QLatin1String("otf") && ext != QLatin1String("ttc"))) {
        if (error)
            *error = quesail::trText(QStringLiteral("请选择有效的 .ttf、.otf 或 .ttc 字体文件。"));
        return {};
    }
    const QString trimmedDir = dataDirectory.trimmed();
    if (trimmedDir.isEmpty()) {
        if (error)
            *error = quesail::trText(QStringLiteral("无法确定配置目录，无法导入字体。"));
        return {};
    }
    const QDir fontDir(QDir(trimmedDir).filePath(QStringLiteral("fonts")));
    if (!fontDir.exists() && !QDir().mkpath(fontDir.absolutePath())) {
        if (error)
            *error = quesail::trText(QStringLiteral("创建字体目录失败。"));
        return {};
    }

    const QString targetPath = fontDir.filePath(src.fileName());
    const bool sameFile = QFileInfo(targetPath).canonicalFilePath() == src.canonicalFilePath() &&
                          !targetPath.isEmpty() && QFileInfo::exists(targetPath);
    if (!sameFile) {
        if (QFile::exists(targetPath))
            QFile::remove(targetPath);
        if (!QFile::copy(src.absoluteFilePath(), targetPath)) {
            if (error)
                *error = quesail::trText(QStringLiteral("复制字体文件到配置目录失败。"));
            return {};
        }
    }

    const int id = QFontDatabase::addApplicationFont(targetPath);
    if (id < 0) {
        if (!sameFile)
            QFile::remove(targetPath);
        if (error)
            *error = quesail::trText(QStringLiteral("无法解析该字体文件，请确认字体格式有效。"));
        return {};
    }
    const QStringList families = QFontDatabase::applicationFontFamilies(id);
    if (families.isEmpty()) {
        if (error)
            *error = quesail::trText(QStringLiteral("字体文件中未包含可用的字体族名称。"));
        return {};
    }
    QMutexLocker locker(&uiFontMutex());
    loadedFontFilesStorage().insert(targetPath);
    return families.first();
}

QString currentUiFontFamily() {
    QMutexLocker locker(&uiFontMutex());
    return activeUiFontFamilyStorage();
}

int currentUiFontSizePx() {
    QMutexLocker locker(&uiFontMutex());
    return activeUiFontSizeStorage();
}

void setActiveUiFont(const QString &family, int sizePx) {
    QMutexLocker locker(&uiFontMutex());
    activeUiFontFamilyStorage() = sanitizeFontToken(family);
    activeUiFontSizeStorage() = qBound(10, sizePx, 20);
}

QString resolvedUiFontFamilyCss(const QString &preferredFamily) {
    bool hasBundled = false;
    {
        QMutexLocker locker(&uiFontMutex());
        hasBundled = !bundledFamiliesStorage().isEmpty();
    }
#ifdef Q_OS_WIN
    static const QString kPlatformNativeFallback =
        QStringLiteral("\"Microsoft YaHei UI\",\"Microsoft YaHei\",\"Segoe UI\",sans-serif");
    static const QString kPlatformBundledFallback =
        QStringLiteral("\"Inter\",\"Microsoft YaHei UI\",\"Microsoft YaHei\",\"LXGW Neo XiHei\",\"Segoe UI\",\"Noto Sans CJK SC\",sans-serif");
#elif defined(Q_OS_MACOS)
    static const QString kPlatformNativeFallback =
        QStringLiteral("\"PingFang SC\",\"Hiragino Sans GB\",\"Helvetica Neue\"");
    static const QString kPlatformBundledFallback =
        QStringLiteral("\"PingFang SC\",\"Inter\",\"LXGW Neo XiHei\",\"Hiragino Sans GB\",\"Helvetica Neue\"");
#else
    static const QString kPlatformNativeFallback =
        QStringLiteral("\"Noto Sans CJK SC\",\"Source Han Sans SC\",\"WenQuanYi Micro Hei\",sans-serif");
    static const QString kPlatformBundledFallback =
        QStringLiteral("\"Inter\",\"Noto Sans CJK SC\",\"Source Han Sans SC\",\"LXGW Neo XiHei\",\"WenQuanYi Micro Hei\",\"Microsoft YaHei\",sans-serif");
#endif
    const QString &fallback = hasBundled ? kPlatformBundledFallback : kPlatformNativeFallback;
    const QString cleaned = sanitizeFontToken(preferredFamily);
    if (cleaned.isEmpty())
        return fallback;
    return QStringLiteral("\"%1\",").arg(cleaned) + fallback;
}

void syncNativeWindowTitleBar(QWidget *window, const quesail::ThemeSpec &spec) {
#ifdef Q_OS_MACOS
    syncMacWindowTitleBar(window, spec);
#elif defined(Q_OS_WIN)
    if (!window || !window->isWindow() || !window->testAttribute(Qt::WA_WState_Created))
        return;
    const Qt::WindowFlags flags = window->windowFlags();
    const Qt::WindowType type = window->windowType();
    if ((flags & Qt::FramelessWindowHint) || type == Qt::Popup || type == Qt::ToolTip)
        return;

    using DwmSetWindowAttributeFn = HRESULT(WINAPI *)(HWND, DWORD, LPCVOID, DWORD);
    static const DwmSetWindowAttributeFn setAttr = []() -> DwmSetWindowAttributeFn {
        if (HMODULE dwm = ::LoadLibraryW(L"dwmapi.dll")) {
            return reinterpret_cast<DwmSetWindowAttributeFn>(
                reinterpret_cast<void *>(::GetProcAddress(dwm, "DwmSetWindowAttribute")));
        }
        return nullptr;
    }();
    if (!setAttr)
        return;

    HWND hwnd = reinterpret_cast<HWND>(window->winId());
    if (!hwnd)
        return;

    const BOOL darkMode = spec.isDark ? TRUE : FALSE;
    // DWMWA_USE_IMMERSIVE_DARK_MODE (20 on Win10 20H1+/Win11, 19 on Win10 1809-1909)
    if (FAILED(setAttr(hwnd, 20, &darkMode, sizeof(darkMode))))
        setAttr(hwnd, 19, &darkMode, sizeof(darkMode));

    const QColor captionBg(spec.colors.bgToolbar.isEmpty() ? spec.colors.bgSurface : spec.colors.bgToolbar);
    if (captionBg.isValid()) {
        const COLORREF captionRef = RGB(captionBg.red(), captionBg.green(), captionBg.blue());
        setAttr(hwnd, 35 /* DWMWA_CAPTION_COLOR */, &captionRef, sizeof(captionRef));
    }
    const QColor captionFg(spec.colors.textPrimary);
    if (captionFg.isValid()) {
        const COLORREF textRef = RGB(captionFg.red(), captionFg.green(), captionFg.blue());
        setAttr(hwnd, 36 /* DWMWA_TEXT_COLOR */, &textRef, sizeof(textRef));
    }
#else
    Q_UNUSED(window);
    Q_UNUSED(spec);
#endif
}

void syncNativeAppAppearance(const quesail::ThemeSpec &spec) {
#ifdef Q_OS_MACOS
    syncMacAppAppearance(spec);
#else
    for (QWidget *top : QApplication::topLevelWidgets())
        syncNativeWindowTitleBar(top, spec);
#endif
}

#ifndef Q_OS_MACOS
void configureMacPopupWindow(QWidget *, bool) {}
void releaseMacWindowSurfaces(QWidget *) {}
void trimMacHiddenWindowResources() {}
#endif

} // namespace quesail::ui
