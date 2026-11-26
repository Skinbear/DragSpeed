@echo off
rem Opens Video\Ceshi.mp4 in a new comp inside After Effects 2026.
rem AE is started first and the script is sent only once AE is fully up: launching with
rem "-r script" runs the script before AE finishes starting, which later pops "save changes?"
rem and answering that prompt makes AE show "internal verification failure {no current context}".
rem AE ignores "-r" while it is still initialising even after its main window appears, so the
rem script is re-sent until it writes build\ae_ready.flag (at most 2 tries; AE ignores it for ~40 s after its main window appears).
set "AE_EXE=C:\Program Files\Adobe\Adobe After Effects 2026\Support Files\AfterFX.exe"
set "JSX=%~dp0scripts\open_ceshi.jsx"
set "FLAG=%~dp0build\ae_ready.flag"

if exist "%FLAG%" del "%FLAG%"

tasklist /FI "IMAGENAME eq AfterFX.exe" | "%SystemRoot%\System32\find.exe" /I "AfterFX.exe" >nul
if %ERRORLEVEL% NEQ 0 (
    echo [DragSpeed] Starting Adobe After Effects 2026...
    start "" "%AE_EXE%"
    powershell -NoProfile -Command "$t=Get-Date; while(((Get-Date)-$t).TotalSeconds -lt 180){ $p=Get-Process AfterFX -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowTitle -like '*After Effects* - *' }; if($p){ break }; Start-Sleep -Milliseconds 500 }; Start-Sleep -Seconds 40"
)

set /a TRY=0
:send
set /a TRY+=1
echo [DragSpeed] Opening Video\Ceshi.mp4 in After Effects (try %TRY%)...
"%AE_EXE%" -r "%JSX%"
powershell -NoProfile -Command "$t=Get-Date; while(((Get-Date)-$t).TotalSeconds -lt 60){ if(Test-Path '%FLAG%'){ exit 0 }; Start-Sleep -Milliseconds 500 }; exit 1"
if %ERRORLEVEL% EQU 0 (
    echo [DragSpeed] Test comp ready.
    goto :eof
)
if %TRY% LSS 2 goto send
echo [DragSpeed] AE did not run the script; open Video\Ceshi.mp4 manually.
