$ErrorActionPreference = 'Stop'
Push-Location $PSScriptRoot
try {
    & windres -I . BatteryBar.rc BatteryBar.res.o
    if ($LASTEXITCODE) { throw 'windres failed' }
    & g++ BatteryBar.cpp BatteryBar.res.o -std=c++17 -Os -static -s -municode -mwindows -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0A00 -o BatteryBar.exe -lgdiplus -lgdi32 -lhid -lsetupapi -lBluetoothApis -lbthprops -lole32 -luuid -lcomctl32 -lshell32 -ladvapi32 -luser32
    if ($LASTEXITCODE) { throw 'g++ failed' }
} finally {
    Pop-Location
}
