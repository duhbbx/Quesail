#include "ui_hang_watchdog.hpp"
#include "quesail/app_logger.hpp"
#include "quesail/memory_diagnostics.hpp"

#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutex>
#include <QMutexLocker>
#include <QSaveFile>
#include <QTimer>
#include <QWidget>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <thread>

#if defined(Q_OS_MACOS)
#include <dlfcn.h>
#include <mach/mach.h>
#include <mach/thread_act.h>
#include <mach/thread_status.h>
#include <mach/vm_map.h>
#elif defined(Q_OS_LINUX)
#include <csignal>
#include <dlfcn.h>
#include <execinfo.h>
#include <pthread.h>
#elif defined(Q_OS_WIN)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace quesail::ui {
namespace {

constexpr int kHeartbeatIntervalMs = 100;
constexpr int kWatchdogPollMs = 100;
constexpr int kMaxCapturesInMemory = 64;
constexpr int kMaxPersistedStallFiles = 30;
constexpr int kSevereCooldownMs = 5000;
constexpr int kMaxSeverePerStall = 3;
constexpr int kMaxStackFrames = 64;

QString safeWidgetName(const QWidget *w) {
    if (!w)
        return {};
    const QString name = w->objectName();
    return name.isEmpty() ? QString::fromLatin1(w->metaObject()->className()) : name;
}

#if defined(Q_OS_LINUX) && defined(__GLIBC__)
void *gLinuxCapturedFrames[kMaxStackFrames] = {};
std::atomic<int> gLinuxCapturedCount{0};
std::atomic<bool> gLinuxCaptureReady{false};
std::atomic<bool> gLinuxHandlerInstalled{false};

void linuxStackSampleSignalHandler(int) {
    const int n = ::backtrace(gLinuxCapturedFrames, kMaxStackFrames);
    gLinuxCapturedCount.store(n > 0 ? n : 0, std::memory_order_release);
    gLinuxCaptureReady.store(true, std::memory_order_release);
}
#endif

QString formatFrameAddress(void *addr) {
#if defined(Q_OS_MACOS) || defined(Q_OS_LINUX)
    Dl_info info{};
    if (dladdr(addr, &info) != 0 && info.dli_sname) {
        const char *obj = info.dli_fname ? info.dli_fname : "";
        const char *slash = std::strrchr(obj, '/');
        const QString base = QString::fromUtf8(slash ? slash + 1 : obj);
        const quintptr offset = reinterpret_cast<quintptr>(addr) - reinterpret_cast<quintptr>(info.dli_saddr);
        return QStringLiteral("%1  %2 + 0x%3")
            .arg(base, QString::fromUtf8(info.dli_sname), QString::number(offset, 16));
    }
    if (info.dli_fname) {
        const char *slash = std::strrchr(info.dli_fname, '/');
        const QString base = QString::fromUtf8(slash ? slash + 1 : info.dli_fname);
        const quintptr offset = reinterpret_cast<quintptr>(addr) - reinterpret_cast<quintptr>(info.dli_fbase);
        return QStringLiteral("%1  0x%2 (offset 0x%3)")
            .arg(base,
                 QString::number(reinterpret_cast<quintptr>(addr), 16),
                 QString::number(offset, 16));
    }
#endif
    return QStringLiteral("0x%1").arg(reinterpret_cast<quintptr>(addr), 0, 16);
}

bool isReadableStackPtr(quintptr fp, quintptr sp) {
    if (fp == 0 || (fp & 0x7u) != 0)
        return false;
    if (sp != 0 && fp < sp)
        return false;
    if (sp != 0 && (fp - sp) > (16u * 1024u * 1024u))
        return false;
    return true;
}

} // namespace

struct UiHangWatchdog::Impl {
    QPointer<QApplication> app;
    QTimer *heartbeatTimer = nullptr;

    std::atomic<bool> installed{false};
    std::atomic<bool> enabled{true};
    std::atomic<bool> appActive{true};
    std::atomic<bool> testMode{false};
    std::atomic<int> suppressDepth{0};
    std::atomic<qint64> lightThresholdMs{250};
    std::atomic<qint64> severeThresholdMs{1000};
    std::atomic<qint64> lastHeartbeatSteadyMs{0};

    std::mutex sleepMutex;
    std::condition_variable sleepCv;
    std::atomic<bool> stopRequested{false};
    std::thread watchdogThread;

    mutable QMutex dataMutex;
    QString dataDir;
    QString currentActivity;
    QString activeWindow;
    QString focusWidget;
    QVector<HangCaptureEvent> captures;

#if defined(Q_OS_MACOS)
    mach_port_t mainMachThread = MACH_PORT_NULL;
#elif defined(Q_OS_LINUX) && defined(__GLIBC__)
    pthread_t mainPthread = pthread_t();
    bool hasMainPthread = false;
#elif defined(Q_OS_WIN)
    HANDLE mainThreadHandle = nullptr;
#endif
};

UiActivityScope::UiActivityScope(const QString &activity) {
    UiHangWatchdog::instance().pushActivity(activity, &previous_);
}

UiActivityScope::~UiActivityScope() {
    UiHangWatchdog::instance().popActivity(previous_);
}

SuppressHangWatchdogScope::SuppressHangWatchdogScope() {
    UiHangWatchdog::instance().impl_->suppressDepth.fetch_add(1, std::memory_order_relaxed);
}

SuppressHangWatchdogScope::~SuppressHangWatchdogScope() {
    UiHangWatchdog::instance().impl_->suppressDepth.fetch_sub(1, std::memory_order_relaxed);
}

UiHangWatchdog &UiHangWatchdog::instance() {
    static UiHangWatchdog watchdog;
    return watchdog;
}

UiHangWatchdog::UiHangWatchdog(QObject *parent)
    : QObject(parent), impl_(std::make_unique<Impl>()) {}

UiHangWatchdog::~UiHangWatchdog() {
    shutdown();
}

void UiHangWatchdog::install(QApplication *app, const QString &dataDir) {
    if (!app)
        return;
    setDataDirectory(dataDir);
    if (impl_->installed.exchange(true))
        return;
    impl_->app = app;

    if (QGuiApplication::platformName() == QLatin1String("offscreen") && !impl_->testMode.load())
        impl_->appActive.store(false, std::memory_order_relaxed);
    else
        impl_->appActive.store(app->applicationState() == Qt::ApplicationActive || impl_->testMode.load(),
                               std::memory_order_relaxed);

#if defined(Q_OS_MACOS)
    impl_->mainMachThread = mach_thread_self();
#elif defined(Q_OS_LINUX) && defined(__GLIBC__)
    impl_->mainPthread = pthread_self();
    impl_->hasMainPthread = true;
    if (!gLinuxHandlerInstalled.exchange(true)) {
        struct sigaction sa;
        std::memset(&sa, 0, sizeof(sa));
        sa.sa_handler = linuxStackSampleSignalHandler;
        sigemptyset(&sa.sa_mask);
        sigaction(SIGUSR2, &sa, nullptr);
    }
#elif defined(Q_OS_WIN)
    HANDLE dup = nullptr;
    if (DuplicateHandle(GetCurrentProcess(), GetCurrentThread(),
                        GetCurrentProcess(), &dup,
                        0, FALSE, DUPLICATE_SAME_ACCESS)) {
        impl_->mainThreadHandle = dup;
    }
#endif

    impl_->heartbeatTimer = new QTimer(this);
    impl_->heartbeatTimer->setObjectName(QStringLiteral("uiHangHeartbeatTimer"));
    impl_->heartbeatTimer->setTimerType(Qt::PreciseTimer);
    impl_->heartbeatTimer->setInterval(kHeartbeatIntervalMs);
    connect(impl_->heartbeatTimer, &QTimer::timeout, this, [this] {
        recordHeartbeat();
        if (impl_->app) {
            updateActiveUiContext(safeWidgetName(impl_->app->activeWindow()),
                                  safeWidgetName(impl_->app->focusWidget()));
        }
    });

    connect(app, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
        const bool active = (state == Qt::ApplicationActive) || impl_->testMode.load();
        impl_->appActive.store(active, std::memory_order_relaxed);
        if (active) {
            recordHeartbeat();
            if (impl_->heartbeatTimer && !impl_->heartbeatTimer->isActive())
                impl_->heartbeatTimer->start();
        } else if (impl_->heartbeatTimer && !impl_->testMode.load()) {
            impl_->heartbeatTimer->stop();
        }
    });

    recordHeartbeat();
    if (impl_->appActive.load())
        impl_->heartbeatTimer->start();

    impl_->stopRequested.store(false, std::memory_order_relaxed);
    impl_->watchdogThread = std::thread([this] { watchdogLoop(); });
}

void UiHangWatchdog::shutdown() {
    if (!impl_->installed.exchange(false))
        return;
    if (impl_->heartbeatTimer) {
        impl_->heartbeatTimer->stop();
        delete impl_->heartbeatTimer;
        impl_->heartbeatTimer = nullptr;
    }
    {
        std::lock_guard<std::mutex> lock(impl_->sleepMutex);
        impl_->stopRequested.store(true, std::memory_order_relaxed);
    }
    impl_->sleepCv.notify_all();
    if (impl_->watchdogThread.joinable())
        impl_->watchdogThread.join();
#if defined(Q_OS_MACOS)
    if (impl_->mainMachThread != MACH_PORT_NULL) {
        mach_port_deallocate(mach_task_self(), impl_->mainMachThread);
        impl_->mainMachThread = MACH_PORT_NULL;
    }
#elif defined(Q_OS_WIN)
    if (impl_->mainThreadHandle) {
        CloseHandle(impl_->mainThreadHandle);
        impl_->mainThreadHandle = nullptr;
    }
#endif
}

void UiHangWatchdog::setEnabled(bool enabled) {
    impl_->enabled.store(enabled, std::memory_order_relaxed);
    if (enabled)
        recordHeartbeat();
}

bool UiHangWatchdog::isEnabled() const {
    return impl_->enabled.load(std::memory_order_relaxed);
}

void UiHangWatchdog::setDataDirectory(const QString &dataDir) {
    QMutexLocker lock(&impl_->dataMutex);
    impl_->dataDir = dataDir;
}

void UiHangWatchdog::setLightStallThresholdMs(qint64 ms) {
    impl_->lightThresholdMs.store(qBound(qint64(100), ms, qint64(5000)), std::memory_order_relaxed);
}

qint64 UiHangWatchdog::lightStallThresholdMs() const {
    return impl_->lightThresholdMs.load(std::memory_order_relaxed);
}

void UiHangWatchdog::setSevereHangThresholdMs(qint64 ms) {
    impl_->severeThresholdMs.store(qBound(qint64(300), ms, qint64(15000)), std::memory_order_relaxed);
}

qint64 UiHangWatchdog::severeHangThresholdMs() const {
    return impl_->severeThresholdMs.load(std::memory_order_relaxed);
}

void UiHangWatchdog::setEnableForTesting(bool enabled) {
    impl_->testMode.store(enabled, std::memory_order_relaxed);
    impl_->appActive.store(enabled, std::memory_order_relaxed);
    recordHeartbeat();
}

void UiHangWatchdog::recordHeartbeat() {
    const qint64 now = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    impl_->lastHeartbeatSteadyMs.store(now, std::memory_order_relaxed);
}

void UiHangWatchdog::updateActiveUiContext(const QString &activeWindow, const QString &focusWidget) {
    QMutexLocker lock(&impl_->dataMutex);
    impl_->activeWindow = activeWindow;
    impl_->focusWidget = focusWidget;
}

QString UiHangWatchdog::currentActivity() const {
    QMutexLocker lock(&impl_->dataMutex);
    return impl_->currentActivity;
}

void UiHangWatchdog::pushActivity(const QString &activity, QString *prevOut) {
    QMutexLocker lock(&impl_->dataMutex);
    if (prevOut)
        *prevOut = impl_->currentActivity;
    impl_->currentActivity = activity;
}

void UiHangWatchdog::popActivity(const QString &prev) {
    QMutexLocker lock(&impl_->dataMutex);
    impl_->currentActivity = prev;
}

QStringList UiHangWatchdog::captureMainThreadStackNow() {
    QStringList framesOut;
    void *rawFrames[kMaxStackFrames] = {};
    int frameCount = 0;

#if defined(Q_OS_MACOS)
    const mach_port_t target = impl_->mainMachThread;
    if (target != MACH_PORT_NULL && target != mach_thread_self()) {
        if (thread_suspend(target) == KERN_SUCCESS) {
#if defined(__arm64__) || defined(__aarch64__)
            arm_thread_state64_t state{};
            mach_msg_type_number_t stateCount = ARM_THREAD_STATE64_COUNT;
            if (thread_get_state(target, ARM_THREAD_STATE64,
                                 reinterpret_cast<thread_state_t>(&state), &stateCount) == KERN_SUCCESS) {
                const quintptr pc = quintptr(arm_thread_state64_get_pc(state));
                const quintptr lr = quintptr(arm_thread_state64_get_lr(state));
                quintptr fp = quintptr(arm_thread_state64_get_fp(state));
                const quintptr sp = quintptr(arm_thread_state64_get_sp(state));
                if (pc != 0 && frameCount < kMaxStackFrames)
                    rawFrames[frameCount++] = reinterpret_cast<void *>(pc);
                if (lr != 0 && frameCount < kMaxStackFrames)
                    rawFrames[frameCount++] = reinterpret_cast<void *>(lr);
                for (int i = 0; i < kMaxStackFrames - 2 && isReadableStackPtr(fp, sp); ++i) {
                    quintptr pair[2] = {0, 0};
                    vm_size_t bytesRead = 0;
                    if (vm_read_overwrite(mach_task_self(), vm_address_t(fp), sizeof(pair),
                                          vm_address_t(pair), &bytesRead) != KERN_SUCCESS ||
                        bytesRead != sizeof(pair)) {
                        break;
                    }
                    const quintptr nextFp = pair[0];
                    const quintptr retAddr = pair[1];
                    if (retAddr == 0 || frameCount >= kMaxStackFrames)
                        break;
                    rawFrames[frameCount++] = reinterpret_cast<void *>(retAddr);
                    if (nextFp <= fp)
                        break;
                    fp = nextFp;
                }
            }
#elif defined(__x86_64__)
            x86_thread_state64_t state{};
            mach_msg_type_number_t stateCount = x86_THREAD_STATE64_COUNT;
            if (thread_get_state(target, x86_THREAD_STATE64,
                                 reinterpret_cast<thread_state_t>(&state), &stateCount) == KERN_SUCCESS) {
                const quintptr pc = quintptr(state.__rip);
                quintptr fp = quintptr(state.__rbp);
                const quintptr sp = quintptr(state.__rsp);
                if (pc != 0 && frameCount < kMaxStackFrames)
                    rawFrames[frameCount++] = reinterpret_cast<void *>(pc);
                for (int i = 0; i < kMaxStackFrames - 1 && isReadableStackPtr(fp, sp); ++i) {
                    quintptr pair[2] = {0, 0};
                    vm_size_t bytesRead = 0;
                    if (vm_read_overwrite(mach_task_self(), vm_address_t(fp), sizeof(pair),
                                          vm_address_t(pair), &bytesRead) != KERN_SUCCESS ||
                        bytesRead != sizeof(pair)) {
                        break;
                    }
                    const quintptr nextFp = pair[0];
                    const quintptr retAddr = pair[1];
                    if (retAddr == 0 || frameCount >= kMaxStackFrames)
                        break;
                    rawFrames[frameCount++] = reinterpret_cast<void *>(retAddr);
                    if (nextFp <= fp)
                        break;
                    fp = nextFp;
                }
            }
#endif
            thread_resume(target);
        }
    }
#elif defined(Q_OS_LINUX) && defined(__GLIBC__)
    if (impl_->hasMainPthread && !pthread_equal(pthread_self(), impl_->mainPthread)) {
        gLinuxCaptureReady.store(false, std::memory_order_relaxed);
        gLinuxCapturedCount.store(0, std::memory_order_relaxed);
        if (pthread_kill(impl_->mainPthread, SIGUSR2) == 0) {
            for (int wait = 0; wait < 25; ++wait) {
                if (gLinuxCaptureReady.load(std::memory_order_acquire))
                    break;
                std::this_thread::sleep_for(std::chrono::milliseconds(4));
            }
            if (gLinuxCaptureReady.load(std::memory_order_acquire)) {
                frameCount = qMin(gLinuxCapturedCount.load(std::memory_order_relaxed), kMaxStackFrames);
                for (int i = 0; i < frameCount; ++i)
                    rawFrames[i] = gLinuxCapturedFrames[i];
            }
        }
    }
#elif defined(Q_OS_WIN)
    if (impl_->mainThreadHandle) {
        if (SuspendThread(impl_->mainThreadHandle) != DWORD(-1)) {
            CONTEXT ctx{};
            ctx.ContextFlags = CONTEXT_CONTROL;
            if (GetThreadContext(impl_->mainThreadHandle, &ctx)) {
#if defined(_M_X64) || defined(__x86_64__)
                rawFrames[frameCount++] = reinterpret_cast<void *>(ctx.Rip);
#elif defined(_M_ARM64) || defined(__aarch64__)
                rawFrames[frameCount++] = reinterpret_cast<void *>(ctx.Pc);
#endif
            }
            ResumeThread(impl_->mainThreadHandle);
        }
    }
#endif

    for (int i = 0; i < frameCount; ++i) {
        if (rawFrames[i])
            framesOut.append(formatFrameAddress(rawFrames[i]));
    }
    return framesOut;
}

void UiHangWatchdog::watchdogLoop() {
    qint64 lastReportedBeat = -1;
    qint64 lastSevereCaptureMs = 0;
    int severeInCurrentStall = 0;
    bool lightRecordedForCurrentStall = false;

    while (!impl_->stopRequested.load(std::memory_order_relaxed)) {
        {
            std::unique_lock<std::mutex> lock(impl_->sleepMutex);
            impl_->sleepCv.wait_for(lock, std::chrono::milliseconds(kWatchdogPollMs), [this] {
                return impl_->stopRequested.load(std::memory_order_relaxed);
            });
        }
        if (impl_->stopRequested.load(std::memory_order_relaxed))
            break;
        if (!impl_->enabled.load(std::memory_order_relaxed) ||
            !impl_->appActive.load(std::memory_order_relaxed) ||
            impl_->suppressDepth.load(std::memory_order_relaxed) > 0) {
            continue;
        }

        const qint64 nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        const qint64 lastBeat = impl_->lastHeartbeatSteadyMs.load(std::memory_order_relaxed);
        if (lastBeat <= 0)
            continue;
        if (lastBeat != lastReportedBeat) {
            lastReportedBeat = lastBeat;
            severeInCurrentStall = 0;
            lightRecordedForCurrentStall = false;
        }
        const qint64 lagMs = nowMs - lastBeat;
        const qint64 lightMs = impl_->lightThresholdMs.load(std::memory_order_relaxed);
        const qint64 severeMs = impl_->severeThresholdMs.load(std::memory_order_relaxed);

        if (lagMs < lightMs)
            continue;

        const bool wantSevere = (lagMs >= severeMs) &&
                                (severeInCurrentStall < kMaxSeverePerStall) &&
                                (nowMs - lastSevereCaptureMs >= kSevereCooldownMs || severeInCurrentStall == 0);
        const bool wantLight = (!wantSevere && !lightRecordedForCurrentStall && lagMs >= lightMs);

        if (!wantSevere && !wantLight)
            continue;

        HangCaptureEvent ev;
        ev.timestampUtc = QDateTime::currentDateTimeUtc();
        ev.lagMs = lagMs;
        ev.severe = wantSevere;
        {
            QMutexLocker lock(&impl_->dataMutex);
            ev.activity = impl_->currentActivity;
            ev.activeWindow = impl_->activeWindow;
            ev.focusWidget = impl_->focusWidget;
        }
        const auto mem = quesail::readProcessMemory();
        ev.physicalBytes = mem.physicalBytes;
        ev.residentBytes = mem.residentBytes;
        ev.iosurfaceBytes = mem.iosurfaceBytes;
        ev.breadcrumbs = quesail::recentBreadcrumbs(20);

        if (wantSevere) {
            ev.stackFrames = captureMainThreadStackNow();
            lastSevereCaptureMs = nowMs;
            ++severeInCurrentStall;
            quesail::logMessage(quesail::LogLevel::Warn, QStringLiteral("perf"),
                                QStringLiteral("UI hang detected: lag=%1ms activity=%2 window=%3 frames=%4")
                                    .arg(lagMs)
                                    .arg(ev.activity, ev.activeWindow)
                                    .arg(int(ev.stackFrames.size())));
        } else {
            lightRecordedForCurrentStall = true;
        }

        persistCapture(ev);
        recordCapture(std::move(ev));
    }
}

void UiHangWatchdog::recordCapture(HangCaptureEvent event) {
    QMutexLocker lock(&impl_->dataMutex);
    if (int(impl_->captures.size()) >= kMaxCapturesInMemory)
        impl_->captures.removeFirst();
    impl_->captures.push_back(std::move(event));
}

QString UiHangWatchdog::formatCaptureJson(const HangCaptureEvent &event) {
    QJsonObject obj;
    obj.insert(QStringLiteral("timestampUtc"), event.timestampUtc.toString(Qt::ISODateWithMs));
    obj.insert(QStringLiteral("lagMs"), double(event.lagMs));
    obj.insert(QStringLiteral("severe"), event.severe);
    obj.insert(QStringLiteral("activity"), event.activity);
    obj.insert(QStringLiteral("activeWindow"), event.activeWindow);
    obj.insert(QStringLiteral("focusWidget"), event.focusWidget);
    obj.insert(QStringLiteral("physicalBytes"), double(event.physicalBytes));
    obj.insert(QStringLiteral("residentBytes"), double(event.residentBytes));
    obj.insert(QStringLiteral("iosurfaceBytes"), double(event.iosurfaceBytes));
    QJsonArray frames;
    for (const QString &f : event.stackFrames)
        frames.append(f);
    obj.insert(QStringLiteral("stackFrames"), frames);
    QJsonArray bcs;
    for (const auto &b : event.breadcrumbs) {
        QJsonObject bobj;
        bobj.insert(QStringLiteral("ts"), b.timestampUtc);
        bobj.insert(QStringLiteral("thread"), b.thread);
        bobj.insert(QStringLiteral("category"), b.category);
        bobj.insert(QStringLiteral("action"), b.action);
        bobj.insert(QStringLiteral("detail"), b.detail);
        bcs.append(bobj);
    }
    obj.insert(QStringLiteral("breadcrumbs"), bcs);
    return quesail::redactSecrets(QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Indented)));
}

void UiHangWatchdog::persistCapture(HangCaptureEvent &event) {
    QString baseDir;
    {
        QMutexLocker lock(&impl_->dataMutex);
        baseDir = impl_->dataDir;
    }
    if (baseDir.trimmed().isEmpty())
        return;
    const QString stallsDir = QDir(QDir(baseDir).filePath(QStringLiteral("logs")))
                                  .filePath(QStringLiteral("stalls"));
    QDir().mkpath(stallsDir);
    const QString stamp = event.timestampUtc.toString(QStringLiteral("yyyyMMdd-HHmmss-zzz"));
    const QString fileName = QStringLiteral("stall-%1-%2ms.json").arg(stamp).arg(event.lagMs);
    const QString fullPath = QDir(stallsDir).filePath(fileName);
    const QByteArray payload = formatCaptureJson(event).toUtf8();
    QSaveFile file(fullPath);
    if (file.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
        file.write(payload) == payload.size() && file.commit()) {
        QFile::setPermissions(fullPath, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        event.filePath = fullPath;
    }
    const QFileInfoList files = QDir(stallsDir).entryInfoList(
        QStringList{QStringLiteral("stall-*.json")}, QDir::Files, QDir::Time);
    for (int i = kMaxPersistedStallFiles; i < int(files.size()); ++i)
        QFile::remove(files.at(i).absoluteFilePath());
}

QVector<HangCaptureEvent> UiHangWatchdog::recentCaptures(int maxEntries) const {
    if (maxEntries <= 0)
        return {};
    QMutexLocker lock(&impl_->dataMutex);
    const int count = int(impl_->captures.size());
    const int start = qMax(0, count - maxEntries);
    QVector<HangCaptureEvent> out;
    out.reserve(count - start);
    for (int i = count - 1; i >= start; --i)
        out.push_back(impl_->captures.at(i));
    return out;
}

void UiHangWatchdog::clearCaptures() {
    QMutexLocker lock(&impl_->dataMutex);
    impl_->captures.clear();
}

QVector<HangCaptureEvent> UiHangWatchdog::loadPersistedCaptures(const QString &dataDir, int maxEntries) {
    QVector<HangCaptureEvent> out;
    if (dataDir.trimmed().isEmpty() || maxEntries <= 0)
        return out;
    const QDir stallsDir(QDir(QDir(dataDir).filePath(QStringLiteral("logs")))
                             .filePath(QStringLiteral("stalls")));
    if (!stallsDir.exists())
        return out;
    const QFileInfoList files = stallsDir.entryInfoList(
        QStringList{QStringLiteral("stall-*.json")}, QDir::Files, QDir::Time);
    const int limit = qMin(maxEntries, int(files.size()));
    for (int i = 0; i < limit; ++i) {
        QFile f(files.at(i).absoluteFilePath());
        if (!f.open(QIODevice::ReadOnly))
            continue;
        const QJsonDocument doc = QJsonDocument::fromJson(f.read(256 * 1024));
        if (!doc.isObject())
            continue;
        const QJsonObject obj = doc.object();
        HangCaptureEvent ev;
        ev.timestampUtc = QDateTime::fromString(obj.value(QStringLiteral("timestampUtc")).toString(), Qt::ISODateWithMs).toUTC();
        ev.lagMs = qint64(obj.value(QStringLiteral("lagMs")).toDouble());
        ev.severe = obj.value(QStringLiteral("severe")).toBool();
        ev.activity = obj.value(QStringLiteral("activity")).toString();
        ev.activeWindow = obj.value(QStringLiteral("activeWindow")).toString();
        ev.focusWidget = obj.value(QStringLiteral("focusWidget")).toString();
        ev.physicalBytes = qint64(obj.value(QStringLiteral("physicalBytes")).toDouble());
        ev.residentBytes = qint64(obj.value(QStringLiteral("residentBytes")).toDouble());
        ev.iosurfaceBytes = qint64(obj.value(QStringLiteral("iosurfaceBytes")).toDouble());
        ev.filePath = files.at(i).absoluteFilePath();
        const QJsonArray frames = obj.value(QStringLiteral("stackFrames")).toArray();
        for (const QJsonValue &fv : frames)
            ev.stackFrames.append(fv.toString());
        const QJsonArray bcs = obj.value(QStringLiteral("breadcrumbs")).toArray();
        for (const QJsonValue &bv : bcs) {
            const QJsonObject bobj = bv.toObject();
            quesail::OperationBreadcrumb b;
            b.timestampUtc = bobj.value(QStringLiteral("ts")).toString();
            b.thread = bobj.value(QStringLiteral("thread")).toString();
            b.category = bobj.value(QStringLiteral("category")).toString();
            b.action = bobj.value(QStringLiteral("action")).toString();
            b.detail = bobj.value(QStringLiteral("detail")).toString();
            ev.breadcrumbs.push_back(b);
        }
        out.push_back(std::move(ev));
    }
    return out;
}

} // namespace quesail::ui
