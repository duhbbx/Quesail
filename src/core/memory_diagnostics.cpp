#include "quesail/memory_diagnostics.hpp"
#include "quesail/i18n.hpp"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutex>
#include <QMutexLocker>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <algorithm>
#include <atomic>

#if defined(Q_OS_MACOS)
#include <libproc.h>
#include <limits>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <mach/vm_statistics.h>
#include <malloc/malloc.h>
#include <sys/resource.h>
#include <unistd.h>
#elif defined(Q_OS_LINUX)
#if defined(__GLIBC__)
#include <malloc.h>
#endif
#include <unistd.h>
#elif defined(Q_OS_WIN)
#include <malloc.h>
#include <windows.h>
#include <psapi.h>
#endif

namespace quesail {
namespace {

QString cleanSampleFrameName(QString raw) {
    raw = raw.trimmed();
    static const QRegularExpression addressSuffix(R"(\s+\[0x[0-9a-fA-F]+\](?:\s+.*)?$)");
    raw.remove(addressSuffix);
    static const QRegularExpression offsetSuffix(R"(\s+\+\s+\d+$)");
    raw.remove(offsetSuffix);
    static const QRegularExpression binarySuffix(R"(\s+\(in\s+[^)]+\)(?:\s+\+\s+\d+)?$)");
    raw.remove(binarySuffix);
    raw.replace(QLatin1Char(';'), QLatin1Char(':'));
    raw = raw.simplified();
    if (raw.size() > 240)
        raw = raw.left(239) + QStringLiteral("…");
    return raw;
}

} // namespace

ProcessMemoryInfo readProcessMemory(qint64 pid) {
    ProcessMemoryInfo info;
#if defined(Q_OS_MACOS)
    const pid_t selfPid = getpid();
    const pid_t targetPid = pid > 0 ? pid_t(pid) : selfPid;
    info.pid = qint64(targetPid);
    if (targetPid == selfPid) {
        task_vm_info_data_t vmInfo{};
        mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
        if (task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&vmInfo), &count) == KERN_SUCCESS) {
            info.physicalBytes = qint64(vmInfo.phys_footprint);
            info.residentBytes = qint64(vmInfo.resident_size);
            info.virtualBytes = qint64(vmInfo.virtual_size);
            info.valid = true;
        }
        malloc_statistics_t stats{};
        malloc_zone_statistics(nullptr, &stats);
        info.heapUsedBytes = qint64(stats.size_in_use);
        info.heapAllocatedBytes = qint64(stats.size_allocated);
        info.heapFragmentationBytes = qMax<qint64>(0, info.heapAllocatedBytes - info.heapUsedBytes);

        mach_vm_address_t address = 0;
        natural_t depth = 0;
        const qint64 pageSize = qint64(vm_page_size);
        for (;;) {
            mach_vm_size_t size = 0;
            vm_region_submap_info_data_64_t submapInfo{};
            mach_msg_type_number_t infoCount = VM_REGION_SUBMAP_INFO_COUNT_64;
            const kern_return_t kr = mach_vm_region_recurse(
                mach_task_self(),
                &address,
                &size,
                &depth,
                reinterpret_cast<vm_region_recurse_info_t>(&submapInfo),
                &infoCount);
            if (kr != KERN_SUCCESS)
                break;
            if (submapInfo.is_submap) {
                ++depth;
                continue;
            }
            if (submapInfo.user_tag == VM_MEMORY_IOSURFACE) {
                ++info.iosurfaceRegionCount;
                const qint64 dirtyOrSwapped =
                    qint64(submapInfo.pages_dirtied) + qint64(submapInfo.pages_swapped_out);
                const qint64 regionBytes = dirtyOrSwapped > 0
                    ? qMin<qint64>(qint64(size), dirtyOrSwapped * pageSize)
                    : qMin<qint64>(qint64(size), qint64(submapInfo.pages_resident) * pageSize);
                info.iosurfaceBytes += regionBytes;
            }
            if (size == 0 || address > std::numeric_limits<mach_vm_address_t>::max() - size)
                break;
            address += size;
        }
        return info;
    }
    rusage_info_v4 rusage{};
    if (proc_pid_rusage(targetPid, RUSAGE_INFO_V4, reinterpret_cast<rusage_info_t *>(&rusage)) == 0) {
        info.physicalBytes = qint64(rusage.ri_phys_footprint);
        info.residentBytes = qint64(rusage.ri_resident_size);
        info.valid = true;
    }
    return info;
#elif defined(Q_OS_LINUX)
    const qint64 targetPid = pid > 0 ? pid : qint64(getpid());
    info.pid = targetPid;
    QFile status(QStringLiteral("/proc/%1/status").arg(targetPid));
    if (status.open(QIODevice::ReadOnly)) {
        const auto text = QString::fromUtf8(status.read(64 * 1024));
        const auto parseKb = [&](const QString &key) -> qint64 {
            const QRegularExpression rx(QStringLiteral("^%1:\\s+(\\d+)\\s+kB").arg(key),
                                        QRegularExpression::MultilineOption);
            const auto match = rx.match(text);
            return match.hasMatch() ? match.captured(1).toLongLong() * 1024 : 0;
        };
        info.residentBytes = parseKb(QStringLiteral("VmRSS"));
        info.physicalBytes = info.residentBytes;
        info.virtualBytes = parseKb(QStringLiteral("VmSize"));
        info.valid = info.residentBytes > 0 || info.virtualBytes > 0;
    }
    return info;
#elif defined(Q_OS_WIN)
    const DWORD targetPid = pid > 0 ? DWORD(pid) : GetCurrentProcessId();
    info.pid = qint64(targetPid);
    HANDLE handle = targetPid == GetCurrentProcessId()
        ? GetCurrentProcess()
        : OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, targetPid);
    if (handle) {
        PROCESS_MEMORY_COUNTERS_EX pmc{};
        if (GetProcessMemoryInfo(handle, reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&pmc), sizeof(pmc))) {
            info.residentBytes = qint64(pmc.WorkingSetSize);
            info.physicalBytes = qint64(pmc.PrivateUsage);
            info.virtualBytes = qint64(pmc.PagefileUsage);
            info.valid = true;
        }
        if (handle != GetCurrentProcess())
            CloseHandle(handle);
    }
    return info;
#else
    info.pid = pid > 0 ? pid : QCoreApplication::applicationPid();
    return info;
#endif
}

void releaseUnusedProcessMemory() {
#if defined(Q_OS_MACOS)
    malloc_zone_pressure_relief(nullptr, 0);
#elif defined(Q_OS_LINUX) && defined(__GLIBC__)
    malloc_trim(0);
#elif defined(Q_OS_WIN)
    _heapmin();
    EmptyWorkingSet(GetCurrentProcess());
#endif
}

namespace {

constexpr int kMaxResourceTimelineSamples = 300;

struct CpuSampleState {
    QMutex mutex;
    qint64 lastWallMs = 0;
    qint64 lastProcCpuUs = 0;
    qint64 lastMainCpuUs = 0;
    QVector<ProcessResourceSample> timeline;
};

CpuSampleState &resourceState() {
    static CpuSampleState state;
    return state;
}

void readCpuCountersUs(qint64 *procCpuUs, int *threadCount, int *openHandles) {
    *procCpuUs = 0;
    *threadCount = 0;
    *openHandles = 0;
#if defined(Q_OS_MACOS)
    task_thread_times_info_data_t tti{};
    mach_msg_type_number_t count = TASK_THREAD_TIMES_INFO_COUNT;
    if (task_info(mach_task_self(), TASK_THREAD_TIMES_INFO,
                  reinterpret_cast<task_info_t>(&tti), &count) == KERN_SUCCESS) {
        const qint64 userUs = qint64(tti.user_time.seconds) * 1000000 + tti.user_time.microseconds;
        const qint64 sysUs = qint64(tti.system_time.seconds) * 1000000 + tti.system_time.microseconds;
        *procCpuUs += userUs + sysUs;
    }
    struct rusage ru{};
    if (getrusage(RUSAGE_SELF, &ru) == 0) {
        const qint64 ruTotal = qint64(ru.ru_utime.tv_sec) * 1000000 + ru.ru_utime.tv_usec +
                               qint64(ru.ru_stime.tv_sec) * 1000000 + ru.ru_stime.tv_usec;
        if (ruTotal > *procCpuUs)
            *procCpuUs = ruTotal;
    }
    thread_act_array_t threads = nullptr;
    mach_msg_type_number_t threadCountMach = 0;
    if (task_threads(mach_task_self(), &threads, &threadCountMach) == KERN_SUCCESS) {
        *threadCount = int(threadCountMach);
        for (mach_msg_type_number_t i = 0; i < threadCountMach; ++i)
            mach_port_deallocate(mach_task_self(), threads[i]);
        vm_deallocate(mach_task_self(), reinterpret_cast<vm_address_t>(threads),
                      threadCountMach * sizeof(thread_act_t));
    }
#elif defined(Q_OS_LINUX)
    QFile statFile(QStringLiteral("/proc/self/stat"));
    if (statFile.open(QIODevice::ReadOnly)) {
        const QByteArray raw = statFile.read(4096);
        const int closeParen = raw.lastIndexOf(')');
        if (closeParen > 0) {
            const auto fields = raw.mid(closeParen + 2).split(' ');
            if (int(fields.size()) > 17) {
                const qint64 utime = fields.at(11).toLongLong();
                const qint64 stime = fields.at(12).toLongLong();
                *threadCount = fields.at(17).toInt();
                const long hz = sysconf(_SC_CLK_TCK);
                if (hz > 0)
                    *procCpuUs = ((utime + stime) * 1000000) / hz;
            }
        }
    }
    QDir fdDir(QStringLiteral("/proc/self/fd"));
    if (fdDir.exists())
        *openHandles = int(fdDir.entryList(QDir::NoDotAndDotDot | QDir::AllEntries).size());
#elif defined(Q_OS_WIN)
    FILETIME creation{}, exitTime{}, kernel{}, user{};
    if (GetProcessTimes(GetCurrentProcess(), &creation, &exitTime, &kernel, &user)) {
        ULARGE_INTEGER k{}, u{};
        k.LowPart = kernel.dwLowDateTime;
        k.HighPart = kernel.dwHighDateTime;
        u.LowPart = user.dwLowDateTime;
        u.HighPart = user.dwHighDateTime;
        *procCpuUs = qint64((k.QuadPart + u.QuadPart) / 10ULL);
    }
    DWORD handles = 0;
    if (GetProcessHandleCount(GetCurrentProcess(), &handles))
        *openHandles = int(handles);
#endif
}

} // namespace

ProcessResourceSample sampleProcessResource(qint64 uiLagMs, double estimatedFps) {
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    const ProcessMemoryInfo mem = readProcessMemory();
    qint64 procCpuUs = 0;
    int threads = 0;
    int handles = 0;
    readCpuCountersUs(&procCpuUs, &threads, &handles);

    ProcessResourceSample sample;
    sample.timestampMs = nowMs;
    sample.physicalBytes = mem.physicalBytes;
    sample.residentBytes = mem.residentBytes;
    sample.heapUsedBytes = mem.heapUsedBytes;
    sample.iosurfaceBytes = mem.iosurfaceBytes;
    sample.threadCount = threads;
    sample.openHandleCount = handles;
    sample.uiLagMs = qMax<qint64>(0, uiLagMs);
    sample.estimatedFps = qBound(0.0, estimatedFps, 240.0);

    auto &state = resourceState();
    QMutexLocker lock(&state.mutex);
    if (state.lastWallMs > 0 && nowMs > state.lastWallMs && procCpuUs >= state.lastProcCpuUs) {
        const double wallUs = double(nowMs - state.lastWallMs) * 1000.0;
        const double deltaCpuUs = double(procCpuUs - state.lastProcCpuUs);
        sample.processCpuPercent = qMax(0.0, (deltaCpuUs / wallUs) * 100.0);
    }
    state.lastWallMs = nowMs;
    state.lastProcCpuUs = procCpuUs;
    Q_UNUSED(state.lastMainCpuUs);
    return sample;
}

void recordResourceSample(const ProcessResourceSample &sample) {
    auto &state = resourceState();
    QMutexLocker lock(&state.mutex);
    if (int(state.timeline.size()) >= kMaxResourceTimelineSamples)
        state.timeline.removeFirst();
    state.timeline.push_back(sample);
}

QVector<ProcessResourceSample> recentResourceSamples(int maxSamples) {
    if (maxSamples <= 0)
        return {};
    auto &state = resourceState();
    QMutexLocker lock(&state.mutex);
    const int count = int(state.timeline.size());
    const int start = qMax(0, count - maxSamples);
    QVector<ProcessResourceSample> out;
    out.reserve(count - start);
    for (int i = start; i < count; ++i)
        out.push_back(state.timeline.at(i));
    return out;
}

void clearResourceSamples() {
    auto &state = resourceState();
    QMutexLocker lock(&state.mutex);
    state.timeline.clear();
}

QString resourceTimelineJson(int maxSamples) {
    const auto samples = recentResourceSamples(maxSamples);
    QJsonArray arr;
    for (const auto &s : samples) {
        QJsonObject obj;
        obj.insert(QStringLiteral("ts"), double(s.timestampMs));
        obj.insert(QStringLiteral("cpu"), s.processCpuPercent);
        obj.insert(QStringLiteral("phys"), double(s.physicalBytes));
        obj.insert(QStringLiteral("rss"), double(s.residentBytes));
        obj.insert(QStringLiteral("heap"), double(s.heapUsedBytes));
        obj.insert(QStringLiteral("iosurface"), double(s.iosurfaceBytes));
        obj.insert(QStringLiteral("threads"), s.threadCount);
        obj.insert(QStringLiteral("handles"), s.openHandleCount);
        obj.insert(QStringLiteral("uiLagMs"), double(s.uiLagMs));
        obj.insert(QStringLiteral("fps"), s.estimatedFps);
        arr.append(obj);
    }
    return QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Compact));
}

#ifndef QUESAIL_HAS_JDBC
void setJdbcSharedDirectory(const QString &) {}
QString jdbcSharedDirectory() { return {}; }
QVector<JdbcBridgeMemorySnapshot> inspectJdbcBridges() { return {}; }
bool triggerJdbcBridgeGc() { return false; }
#endif

StackProfileResult parseMacOsSampleOutput(const QString &sampleText, int durationSeconds) {
    StackProfileResult out;
    out.durationSeconds = durationSeconds;
    const auto lines = sampleText.split(QLatin1Char('\n'));
    bool inCallGraph = false;

    struct ActiveFrame {
        int depth = 0;
        QString frame;
        qint64 count = 0;
        qint64 childCount = 0;
    };
    QVector<ActiveFrame> stack;
    QHash<QString, qint64> folded;
    QHash<QString, qint64> selfCounts;
    QHash<QString, qint64> totalCounts;

    const auto flushLeaf = [&](const ActiveFrame &node) {
        const qint64 self = qMax<qint64>(0, node.count - node.childCount);
        if (self <= 0 || stack.isEmpty())
            return;
        QStringList frames;
        frames.reserve(stack.size());
        QSet<QString> seen;
        for (const auto &item : stack) {
            frames << item.frame;
            if (!seen.contains(item.frame)) {
                seen.insert(item.frame);
                totalCounts[item.frame] += self;
            }
        }
        selfCounts[node.frame] += self;
        folded[frames.join(QLatin1Char(';'))] += self;
        out.totalSamples += self;
    };

    static const QRegularExpression callLine(R"(^([ +!:|]*?)(\d+)\s+(.+)$)");
    for (const auto &rawLine : lines) {
        if (!inCallGraph) {
            if (rawLine.trimmed() == QStringLiteral("Call graph:"))
                inCallGraph = true;
            continue;
        }
        const auto trimmed = rawLine.trimmed();
        if (trimmed.isEmpty() || trimmed.startsWith(QStringLiteral("Total number in stack")) ||
            trimmed.startsWith(QStringLiteral("Sort by top of stack")) ||
            trimmed.startsWith(QStringLiteral("Binary Images:"))) {
            while (!stack.isEmpty()) {
                flushLeaf(stack.back());
                stack.pop_back();
            }
            break;
        }
        const auto match = callLine.match(rawLine);
        if (!match.hasMatch())
            continue;
        const int depth = int(match.captured(1).size());
        const qint64 count = match.captured(2).toLongLong();
        const QString frame = cleanSampleFrameName(match.captured(3));
        if (count <= 0 || frame.isEmpty())
            continue;

        while (!stack.isEmpty() && stack.back().depth >= depth) {
            flushLeaf(stack.back());
            stack.pop_back();
        }
        if (!stack.isEmpty())
            stack.back().childCount += count;
        stack.push_back({depth, frame, count, 0});
    }
    while (!stack.isEmpty()) {
        flushLeaf(stack.back());
        stack.pop_back();
    }

    out.stacks.reserve(folded.size());
    for (auto it = folded.cbegin(); it != folded.cend(); ++it)
        out.stacks.push_back({it.key(), it.value()});
    std::sort(out.stacks.begin(), out.stacks.end(), [](const FoldedStackSample &a, const FoldedStackSample &b) {
        return a.stack < b.stack;
    });

    out.hotFrames.reserve(totalCounts.size());
    for (auto it = totalCounts.cbegin(); it != totalCounts.cend(); ++it)
        out.hotFrames.push_back({it.key(), selfCounts.value(it.key(), 0), it.value()});
    std::sort(out.hotFrames.begin(), out.hotFrames.end(), [](const HotFrameEntry &a, const HotFrameEntry &b) {
        if (a.totalSamples != b.totalSamples)
            return a.totalSamples > b.totalSamples;
        if (a.selfSamples != b.selfSamples)
            return a.selfSamples > b.selfSamples;
        return a.frame < b.frame;
    });

    if (out.stacks.isEmpty() && out.error.isEmpty())
        out.error = QStringLiteral("未采集到有效的调用栈样本");
    return out;
}

StackProfileResult parseLinuxPerfScriptOutput(const QString &perfScriptText, int durationSeconds) {
    StackProfileResult out;
    out.durationSeconds = durationSeconds;
    const auto lines = perfScriptText.split(QLatin1Char('\n'));

    QHash<QString, qint64> folded;
    QHash<QString, qint64> selfCounts;
    QHash<QString, qint64> totalCounts;
    QStringList currentLeafToRoot;

    static const QRegularExpression stackLine(R"(^\s+[0-9a-fA-F]+\s+(.+)$)");
    static const QRegularExpression offsetHex(R"(\+0x[0-9a-fA-F]+$)");
    static const QRegularExpression trailingModule(R"(\s+\((?:in\s+)?[^)]+\)$)");

    const auto cleanPerfFrame = [](QString raw) -> QString {
        raw = raw.trimmed();
        raw.remove(trailingModule);
        raw = raw.trimmed();
        raw.remove(offsetHex);
        raw.replace(QLatin1Char(';'), QLatin1Char(':'));
        raw = raw.simplified();
        if (raw.size() > 240)
            raw = raw.left(239) + QStringLiteral("…");
        return raw;
    };

    const auto flushSample = [&]() {
        if (currentLeafToRoot.isEmpty())
            return;
        QStringList rootToLeaf;
        rootToLeaf.reserve(currentLeafToRoot.size());
        for (int i = currentLeafToRoot.size() - 1; i >= 0; --i)
            rootToLeaf.push_back(currentLeafToRoot.at(i));
        QSet<QString> seen;
        for (const auto &frame : rootToLeaf) {
            if (!seen.contains(frame)) {
                seen.insert(frame);
                totalCounts[frame] += 1;
            }
        }
        selfCounts[rootToLeaf.constLast()] += 1;
        folded[rootToLeaf.join(QLatin1Char(';'))] += 1;
        out.totalSamples += 1;
        currentLeafToRoot.clear();
    };

    for (const auto &rawLine : lines) {
        const auto trimmed = rawLine.trimmed();
        if (trimmed.isEmpty()) {
            flushSample();
            continue;
        }
        if (rawLine.startsWith(QLatin1Char('#')) || rawLine.startsWith(QLatin1Char('[')))
            continue;
        if (!rawLine.at(0).isSpace()) {
            flushSample();
            continue;
        }
        const auto match = stackLine.match(rawLine);
        if (!match.hasMatch())
            continue;
        const QString frame = cleanPerfFrame(match.captured(1));
        if (!frame.isEmpty())
            currentLeafToRoot.push_back(frame);
    }
    flushSample();

    out.stacks.reserve(folded.size());
    for (auto it = folded.cbegin(); it != folded.cend(); ++it)
        out.stacks.push_back({it.key(), it.value()});
    std::sort(out.stacks.begin(), out.stacks.end(), [](const FoldedStackSample &a, const FoldedStackSample &b) {
        return a.stack < b.stack;
    });

    out.hotFrames.reserve(totalCounts.size());
    for (auto it = totalCounts.cbegin(); it != totalCounts.cend(); ++it)
        out.hotFrames.push_back({it.key(), selfCounts.value(it.key(), 0), it.value()});
    std::sort(out.hotFrames.begin(), out.hotFrames.end(), [](const HotFrameEntry &a, const HotFrameEntry &b) {
        if (a.totalSamples != b.totalSamples)
            return a.totalSamples > b.totalSamples;
        if (a.selfSamples != b.selfSamples)
            return a.selfSamples > b.selfSamples;
        return a.frame < b.frame;
    });

    if (out.stacks.isEmpty() && out.error.isEmpty())
        out.error = QStringLiteral("未从 perf script 解析到有效调用栈样本");
    return out;
}

StackProfileResult captureProcessCpuProfile(qint64 pid, int durationSeconds) {
    const int seconds = qBound(1, durationSeconds, 30);
    const qint64 targetPid = pid > 0 ? pid : QCoreApplication::applicationPid();
#if defined(Q_OS_MACOS)
    QProcess sample;
    sample.setProgram(QStringLiteral("/usr/bin/sample"));
    sample.setArguments({QString::number(targetPid), QString::number(seconds), QStringLiteral("-mayDie")});
    sample.start();
    if (!sample.waitForStarted(3000)) {
        StackProfileResult fail;
        fail.durationSeconds = seconds;
        fail.error = QStringLiteral("无法启动 macOS /usr/bin/sample 工具");
        return fail;
    }
    if (!sample.waitForFinished((seconds + 15) * 1000)) {
        sample.kill();
        sample.waitForFinished(1000);
        StackProfileResult fail;
        fail.durationSeconds = seconds;
        fail.error = QStringLiteral("CPU 采样超时");
        return fail;
    }
    const QString stdoutText = QString::fromUtf8(sample.readAllStandardOutput());
    const QString stderrText = QString::fromUtf8(sample.readAllStandardError());
    if (sample.exitStatus() != QProcess::NormalExit || sample.exitCode() != 0) {
        StackProfileResult fail;
        fail.durationSeconds = seconds;
        fail.error = stderrText.trimmed().isEmpty()
            ? quesail::trText(QStringLiteral("sample 执行失败（退出码 %1）")).arg(sample.exitCode())
            : stderrText.trimmed();
        return fail;
    }
    auto parsed = parseMacOsSampleOutput(stdoutText, seconds);
    parsed.rawSummary = stdoutText.left(64 * 1024);
    return parsed;
#elif defined(Q_OS_LINUX)
    const QString perfBin = QStandardPaths::findExecutable(QStringLiteral("perf"));
    if (perfBin.isEmpty()) {
        StackProfileResult fail;
        fail.durationSeconds = seconds;
        fail.error = QStringLiteral("未找到 Linux perf 命令，请安装 linux-tools / perf 后重试，或使用 ./scripts/profile-flamegraph.sh。");
        return fail;
    }
    QTemporaryDir tempDir;
    if (!tempDir.isValid()) {
        StackProfileResult fail;
        fail.durationSeconds = seconds;
        fail.error = QStringLiteral("无法创建临时采样目录");
        return fail;
    }
    const QString dataFile = tempDir.filePath(QStringLiteral("perf.data"));
    QProcess record;
    record.setProgram(perfBin);
    record.setArguments({
        QStringLiteral("record"),
        QStringLiteral("-F"), QStringLiteral("99"),
        QStringLiteral("-g"),
        QStringLiteral("-p"), QString::number(targetPid),
        QStringLiteral("-o"), dataFile,
        QStringLiteral("--"),
        QStringLiteral("sleep"), QString::number(seconds)
    });
    record.start();
    if (!record.waitForStarted(3000)) {
        StackProfileResult fail;
        fail.durationSeconds = seconds;
        fail.error = QStringLiteral("无法启动 Linux perf 采样进程");
        return fail;
    }
    if (!record.waitForFinished((seconds + 20) * 1000)) {
        record.kill();
        record.waitForFinished(1000);
        StackProfileResult fail;
        fail.durationSeconds = seconds;
        fail.error = QStringLiteral("perf 采样超时");
        return fail;
    }
    if (record.exitStatus() != QProcess::NormalExit || record.exitCode() != 0) {
        const QString err = QString::fromUtf8(record.readAllStandardError()).trimmed();
        StackProfileResult fail;
        fail.durationSeconds = seconds;
        fail.error = quesail::trText(QStringLiteral("perf record 失败：%1（若报权限不足，请检查 /proc/sys/kernel/perf_event_paranoid）"))
            .arg(err.isEmpty() ? quesail::trText(QStringLiteral("退出码 %1")).arg(record.exitCode()) : err);
        return fail;
    }
    QProcess script;
    script.setProgram(perfBin);
    script.setArguments({QStringLiteral("script"), QStringLiteral("-i"), dataFile});
    script.start();
    if (!script.waitForFinished(30000) || script.exitStatus() != QProcess::NormalExit || script.exitCode() != 0) {
        const QString err = QString::fromUtf8(script.readAllStandardError()).trimmed();
        StackProfileResult fail;
        fail.durationSeconds = seconds;
        fail.error = err.isEmpty() ? QStringLiteral("perf script 解析失败") : err;
        return fail;
    }
    const QString stdoutText = QString::fromUtf8(script.readAllStandardOutput());
    auto parsed = parseLinuxPerfScriptOutput(stdoutText, seconds);
    parsed.rawSummary = stdoutText.left(64 * 1024);
    return parsed;
#elif defined(Q_OS_WIN)
    Q_UNUSED(targetPid);
    StackProfileResult unsupported;
    unsupported.durationSeconds = seconds;
    unsupported.error = QStringLiteral("Windows 暂不支持进程内直接采样，请使用 scripts\\diagnostics-windows.ps1、wpr -start CPU 或 Visual Studio 诊断工具（详见 docs/profiling-and-memory-diagnostics.md）。");
    return unsupported;
#else
    Q_UNUSED(targetPid);
    StackProfileResult unsupported;
    unsupported.durationSeconds = seconds;
    unsupported.error = QStringLiteral("当前平台请在命令行采集火焰图，详见 docs/profiling-and-memory-diagnostics.md。");
    return unsupported;
#endif
}

QString formatFoldedStacks(const QVector<FoldedStackSample> &stacks) {
    QStringList lines;
    lines.reserve(stacks.size());
    for (const auto &entry : stacks)
        lines << QStringLiteral("%1 %2").arg(entry.stack).arg(entry.samples);
    return lines.join(QLatin1Char('\n')) + (lines.isEmpty() ? QString{} : QStringLiteral("\n"));
}

QString buildFlameGraphHtml(const QVector<FoldedStackSample> &stacks, const QString &title) {
    QJsonArray data;
    for (const auto &entry : stacks) {
        if (entry.samples > 0 && !entry.stack.isEmpty())
            data.append(QJsonArray{entry.stack, entry.samples});
    }
    auto json = QString::fromUtf8(QJsonDocument(data).toJson(QJsonDocument::Compact));
    json.replace(QStringLiteral("</"), QStringLiteral("<\\/"));

    const QString safeTitle = title.toHtmlEscaped();
    return QStringLiteral(R"HTML(<!DOCTYPE html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<title>%1</title>
<style>
  body { font-family: -apple-system, BlinkMacSystemFont, "Segoe UI", sans-serif; margin: 16px; background: #fafbfd; color: #1f2937; }
  .toolbar { display: flex; flex-wrap: wrap; gap: 8px; align-items: center; margin-bottom: 12px; }
  h1 { font-size: 16px; margin: 0 12px 0 0; }
  input { padding: 5px 8px; border: 1px solid #cbd5e1; border-radius: 6px; min-width: 240px; }
  button { padding: 5px 10px; border: 1px solid #cbd5e1; background: #fff; border-radius: 6px; cursor: pointer; }
  button:hover { background: #f1f5f9; }
  .info { color: #475569; font-size: 12px; margin-left: auto; }
  svg { width: 100%; display: block; background: #fff; border: 1px solid #e2e8f0; border-radius: 8px; }
  .frame rect { stroke: #fff; stroke-width: 0.6; cursor: pointer; }
  .frame:hover rect { stroke: #0f172a; stroke-width: 1; }
  .frame text { font-size: 11px; fill: #111827; pointer-events: none; font-family: ui-monospace, SFMono-Regular, Menlo, monospace; }
  #tooltip { position: fixed; display: none; pointer-events: none; background: rgba(15, 23, 42, 0.92); color: #f8fafc; padding: 6px 10px; border-radius: 6px; font-size: 12px; max-width: 560px; word-break: break-all; z-index: 10; }
</style>
</head>
<body>
<div class="toolbar">
  <h1>%1</h1>
  <input id="search" type="search" placeholder="搜索函数或模块名称">
  <button id="reset">重置缩放</button>
  <span id="summary" class="info"></span>
</div>
<svg id="chart"></svg>
<div id="tooltip"></div>
<script>
const SAMPLES = %2;
function buildTree(entries) {
  const root = { name: "all", value: 0, children: new Map(), depth: 0 };
  for (const [stack, count] of entries) {
    root.value += count;
    let node = root;
    const parts = stack.split(";");
    for (let i = 0; i < parts.length; ++i) {
      const part = parts[i];
      let child = node.children.get(part);
      if (!child) {
        child = { name: part, value: 0, children: new Map(), depth: i + 1 };
        node.children.set(part, child);
      }
      child.value += count;
      node = child;
    }
  }
  return root;
}
function hashColor(name, matched) {
  if (matched) return "#d946ef";
  let h = 2166136261;
  for (let i = 0; i < name.length; ++i) h = Math.imul(h ^ name.charCodeAt(i), 16777619);
  const r = 205 + ((h >>> 0) % 45);
  const g = 90 + ((h >>> 8) % 120);
  const b = 55 + ((h >>> 16) % 50);
  return `rgb(${r},${g},${b})`;
}
const root = buildTree(SAMPLES);
let focusNode = root;
let query = "";
const svg = document.getElementById("chart");
const tooltip = document.getElementById("tooltip");
const summary = document.getElementById("summary");
function maxDepth(node) {
  let d = node.depth;
  for (const child of node.children.values()) d = Math.max(d, maxDepth(child));
  return d;
}
function render() {
  const width = Math.max(960, svg.clientWidth || 1200);
  const rowHeight = 20;
  const depthSpan = Math.max(1, maxDepth(focusNode) - focusNode.depth + 1);
  const height = depthSpan * rowHeight + 24;
  svg.setAttribute("viewBox", `0 0 ${width} ${height}`);
  svg.setAttribute("height", String(height));
  while (svg.firstChild) svg.removeChild(svg.firstChild);
  const ns = "http://www.w3.org/2000/svg";
  const baseTotal = Math.max(1, focusNode.value);
  summary.textContent = `总采样: ${root.value} · 当前视图: ${focusNode.value} (${(100 * focusNode.value / Math.max(1, root.value)).toFixed(1)}%)`;

  function draw(node, x, spanWidth) {
    if (spanWidth < 0.8) return;
    const y = height - (node.depth - focusNode.depth + 1) * rowHeight - 8;
    const g = document.createElementNS(ns, "g");
    g.setAttribute("class", "frame");
    const rect = document.createElementNS(ns, "rect");
    rect.setAttribute("x", x.toFixed(2));
    rect.setAttribute("y", y.toFixed(2));
    rect.setAttribute("width", Math.max(0.8, spanWidth).toFixed(2));
    rect.setAttribute("height", String(rowHeight - 1));
    const matched = query && node.name.toLowerCase().includes(query);
    rect.setAttribute("fill", hashColor(node.name, matched));
    g.appendChild(rect);
    if (spanWidth > 36) {
      const text = document.createElementNS(ns, "text");
      text.setAttribute("x", (x + 4).toFixed(2));
      text.setAttribute("y", (y + 14).toFixed(2));
      const maxChars = Math.max(1, Math.floor((spanWidth - 6) / 6.6));
      text.textContent = node.name.length > maxChars ? node.name.slice(0, maxChars - 1) + "…" : node.name;
      g.appendChild(text);
    }
    g.addEventListener("click", () => { focusNode = node; render(); });
    g.addEventListener("mousemove", (ev) => {
      const pct = (100 * node.value / Math.max(1, root.value)).toFixed(2);
      tooltip.textContent = `${node.name} — ${node.value} samples (${pct}%)`;
      tooltip.style.display = "block";
      tooltip.style.left = Math.min(window.innerWidth - 360, ev.clientX + 12) + "px";
      tooltip.style.top = Math.max(8, ev.clientY - 28) + "px";
    });
    g.addEventListener("mouseleave", () => { tooltip.style.display = "none"; });
    svg.appendChild(g);

    const children = Array.from(node.children.values()).sort((a, b) => a.name.localeCompare(b.name));
    let cx = x;
    for (const child of children) {
      const cw = (child.value / baseTotal) * width;
      draw(child, cx, cw);
      cx += cw;
    }
  }
  draw(focusNode, 0, width);
}
document.getElementById("reset").addEventListener("click", () => { focusNode = root; render(); });
document.getElementById("search").addEventListener("input", (e) => { query = e.target.value.trim().toLowerCase(); render(); });
window.addEventListener("resize", render);
render();
</script>
</body>
</html>
)HTML").arg(safeTitle, json);
}

} // namespace quesail
