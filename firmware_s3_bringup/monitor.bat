@echo off
setlocal

set "PORT=COM9"
set "ACTION=monitor"

if /i "%~1"=="flash" (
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
echo [ESP-IDF] Port: %PORT% ^| Action: %ACTION%
echo [Tip] Ctrl+T roi Ctrl+R: Reset chip ^| Ctrl+]: Thoat monitor
echo.
idf.py -p %PORT% %ACTION%
endlocal
