@echo off
setlocal

set "PORT=COM12"
set "ACTION=monitor"

if /i "%~1"=="build" (
    set "ACTION=build"
) else if /i "%~1"=="flash" (
    set "ACTION=flash monitor"
    if not "%~2"=="" set "PORT=%~2"
) else (
    if not "%~1"=="" set "PORT=%~1"
    if /i "%~2"=="flash" set "ACTION=flash monitor"
)

set "IDF_TOOLS_PATH=C:\ESP_IDF\Env"
set "IDF_PATH=C:\ESP_IDF\Env\frameworks\esp-idf-v5.4.3"

call "%IDF_TOOLS_PATH%\idf_cmd_init.bat"
if errorlevel 1 exit /b %errorlevel%

cd /d "%~dp0"
echo.
echo [KxWatch ESP-IDF] Action: %ACTION% ^| Port: %PORT%
echo [Tip] Ctrl+T roi Ctrl+R: Reset chip ^| Ctrl+]: Thoat monitor
echo.
if /i "%ACTION%"=="build" (
    idf.py build
) else (
    idf.py -p %PORT% %ACTION%
)
endlocal
