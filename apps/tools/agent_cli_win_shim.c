#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <stddef.h>

static void ensureInheritableStdHandle(DWORD stdId) {
    HANDLE handle = GetStdHandle(stdId);
    if (handle != NULL && handle != INVALID_HANDLE_VALUE) {
        SetHandleInformation(handle, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    }
}

static const wchar_t *skipFirstArgument(const wchar_t *cmdLine) {
    const wchar_t *p = cmdLine;
    if (*p == L'"') {
        ++p;
        while (*p != L'\0' && *p != L'"') {
            ++p;
        }
        if (*p == L'"') {
            ++p;
        }
    } else {
        while (*p != L'\0' && *p != L' ' && *p != L'\t') {
            ++p;
        }
    }
    while (*p == L' ' || *p == L'\t') {
        ++p;
    }
    return p;
}

int main(void) {
    wchar_t modulePath[MAX_PATH * 4];
    DWORD pathLen = GetModuleFileNameW(NULL, modulePath, (DWORD)(sizeof(modulePath) / sizeof(modulePath[0])));
    if (pathLen == 0 || pathLen >= (DWORD)(sizeof(modulePath) / sizeof(modulePath[0]))) {
        return 1;
    }

    wchar_t *lastSlash = NULL;
    for (DWORD i = 0; i < pathLen; ++i) {
        if (modulePath[i] == L'\\' || modulePath[i] == L'/') {
            lastSlash = &modulePath[i];
        }
    }
    const size_t dirLen = lastSlash ? (size_t)(lastSlash - modulePath + 1) : 0;
    const wchar_t targetName[] = L"quesail.exe";
    const size_t targetNameLen = (sizeof(targetName) / sizeof(targetName[0])) - 1;
    if (dirLen + targetNameLen + 1 > sizeof(modulePath) / sizeof(modulePath[0])) {
        return 1;
    }

    wchar_t exePath[MAX_PATH * 4];
    for (size_t i = 0; i < dirLen; ++i) {
        exePath[i] = modulePath[i];
    }
    for (size_t i = 0; i <= targetNameLen; ++i) {
        exePath[dirLen + i] = targetName[i];
    }

    const wchar_t *rawCmd = GetCommandLineW();
    const wchar_t *rest = skipFirstArgument(rawCmd ? rawCmd : L"");
    const size_t restLen = lstrlenW(rest);
    const wchar_t prefix[] = L" --quesail-cli";
    const size_t prefixLen = (sizeof(prefix) / sizeof(prefix[0])) - 1;

    /* Command format: "<dir>\quesail.exe" --quesail-cli[ <rest>] */
    const size_t totalChars = 1 + dirLen + targetNameLen + 1 + prefixLen + (restLen > 0 ? 1 + restLen : 0) + 1;
    wchar_t *childCmd = (wchar_t *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, totalChars * sizeof(wchar_t));
    if (!childCmd) {
        return 1;
    }

    size_t pos = 0;
    childCmd[pos++] = L'"';
    for (size_t i = 0; i < dirLen + targetNameLen; ++i) {
        childCmd[pos++] = exePath[i];
    }
    childCmd[pos++] = L'"';
    for (size_t i = 0; i < prefixLen; ++i) {
        childCmd[pos++] = prefix[i];
    }
    if (restLen > 0) {
        childCmd[pos++] = L' ';
        for (size_t i = 0; i < restLen; ++i) {
            childCmd[pos++] = rest[i];
        }
    }
    childCmd[pos] = L'\0';

    ensureInheritableStdHandle(STD_INPUT_HANDLE);
    ensureInheritableStdHandle(STD_OUTPUT_HANDLE);
    ensureInheritableStdHandle(STD_ERROR_HANDLE);

    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);

    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));

    HANDLE job = CreateJobObjectW(NULL, NULL);
    if (job != NULL) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli;
        ZeroMemory(&jeli, sizeof(jeli));
        jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli))) {
            CloseHandle(job);
            job = NULL;
        }
    }

    SetConsoleCtrlHandler(NULL, TRUE);

    DWORD creationFlags = CREATE_SUSPENDED;
    if (!CreateProcessW(exePath, childCmd, NULL, NULL, TRUE, creationFlags, NULL, NULL, &si, &pi)) {
        const DWORD err = GetLastError();
        (void)err;
        if (job != NULL) {
            CloseHandle(job);
        }
        HeapFree(GetProcessHeap(), 0, childCmd);
        return 1;
    }

    HeapFree(GetProcessHeap(), 0, childCmd);
    if (job != NULL) {
        AssignProcessToJobObject(job, pi.hProcess);
    }
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);

    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD exitCode = 1;
    GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(pi.hProcess);
    if (job != NULL) {
        CloseHandle(job);
    }
    return (int)exitCode;
}
