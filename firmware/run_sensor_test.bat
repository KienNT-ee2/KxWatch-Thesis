@echo off
setlocal

REM ============================================================================
REM KxWatch Sensor Detection & Stability Test (Isolated Build: build_sensor_test)
REM Usage:
REM   run_sensor_test.bat            -> Build only (verify compilation)
REM   run_sensor_test.bat COM12      -> Build + Flash + Monitor on COM12 (USB-C PCB)
REM   run_sensor_test.bat monitor COM12 -> Monitor only on COM12
REM ============================================================================

set "IDF_TOOLS_PATH=C:\ESP_IDF\Env"
set "IDF_PATH=C:\ESP_IDF\Env\frameworks\esp-idf-v5.4.3"

call "%IDF_TOOLS_PATH%\idf_cmd_init.bat"
if errorlevel 1 exit /b %errorlevel%

cd /d "%~dp0"

set "BUILD_DIR=build_sensor_test"
set "SDKCFG=sdkconfig.sensor_test.gen"
set "DEFAULTS=sdkconfig.defaults;sdkconfig.sensor_test"

if "%~1"=="" (
    echo [KxWatch] Building Sensor Test firmware into %BUILD_DIR%...
    idf.py -B "%BUILD_DIR%" -D "SDKCONFIG=%SDKCFG%" -D "SDKCONFIG_DEFAULTS=%DEFAULTS%" build
    exit /b %errorlevel%
)

if /i "%~1"=="monitor" (
    set "PORT=%~2"
    if "%PORT%"=="" set "PORT=COM12"
    echo [KxWatch] Opening monitor on %PORT%...
    idf.py -B "%BUILD_DIR%" -p "%PORT%" monitor
    exit /b %errorlevel%
)

set "PORT=%~1"
echo [KxWatch] Building, Flashing & Monitoring Sensor Test on %PORT%...
echo [Tip] Ctrl+T then Ctrl+R: Reset board ^| Ctrl+]: Exit monitor
idf.py -B "%BUILD_DIR%" -D "SDKCONFIG=%SDKCFG%" -D "SDKCONFIG_DEFAULTS=%DEFAULTS%" -p "%PORT%" flash monitor
endlocal
