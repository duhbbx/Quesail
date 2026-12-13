param(
    [int]$ProcessId = 0,
    [int]$ProfileSeconds = 0,
    [int]$JrePid = 0,
    [switch]$AsanGuide
)

if ($AsanGuide) {
    Write-Host "Windows AddressSanitizer / CRT Leak Build Guide:"
    Write-Host "  cmake -S . -B build-asan -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_CXX_FLAGS=""/fsanitize=address /Zi"""
    Write-Host "  cmake --build build-asan --parallel"
    Write-Host "  ctest --test-dir build-asan --output-on-failure"
    Write-Host ""
    Write-Host "Note: Legacy Win7 (QUESAIL_WIN7) uses Qt 5.15 + MinGW; prefer Dr. Memory or Qt Creator / Valgrind under Linux for automated leak scans."
    return
}

if ($ProcessId -le 0) {
    $proc = Get-Process -Name "quesail" -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($null -eq $proc) {
        Write-Error "No running quesail.exe process found. Pass -ProcessId <pid> explicitly."
        exit 1
    }
    $ProcessId = $proc.Id
}

$target = Get-Process -Id $ProcessId -ErrorAction Stop
Write-Host "=== Windows Process Memory (PID $($target.Id): $($target.ProcessName)) ==="
Write-Host ("  WorkingSet64 : {0:N2} MB" -f ($target.WorkingSet64 / 1MB))
Write-Host ("  PrivateMemory: {0:N2} MB" -f ($target.PrivateMemorySize64 / 1MB))
Write-Host ("  VirtualMemory: {0:N2} MB" -f ($target.VirtualMemorySize64 / 1MB))
Write-Host ("  Threads      : {0}" -f $target.Threads.Count)
Write-Host ("  Handles      : {0}" -f $target.HandleCount)

if ($JrePid -gt 0 -and (Get-Command jcmd -ErrorAction SilentlyContinue)) {
    Write-Host ""
    Write-Host "=== JRE jcmd ($JrePid) ==="
    & jcmd $JrePid GC.heap_info
    & jcmd $JrePid VM.native_memory summary
}

if ($ProfileSeconds -gt 0) {
    $etlPath = Join-Path (Get-Location) "quesail-cpu-$($target.Id).etl"
    if (Get-Command wpr -ErrorAction SilentlyContinue) {
        Write-Host ""
        Write-Host "Recording CPU profile with WPR for ${ProfileSeconds}s -> $etlPath"
        & wpr -start CPU
        Start-Sleep -Seconds $ProfileSeconds
        & wpr -stop $etlPath
        Write-Host "Saved ETL trace: $etlPath (open with Windows Performance Analyzer / wpa.exe)"
    } else {
        Write-Warning "wpr.exe not found. Install Windows Performance Toolkit or use Visual Studio Performance Profiler."
    }
}
