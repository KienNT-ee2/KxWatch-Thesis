@echo off
setlocal

REM ============================================================================
REM KxWatch Hardware Live Firmware (Isolated Build: build_hw_live)
REM Real I2C0 sensors (with auto LIS2DW12 bypass & MAX30102 PPG_INT fallback)
REM + LittleFS .kxb recording + Wi-Fi HTTP Binary Sync + MQTT QoS 1
REM Usage:
REM   run_hw_live.bat                -> Build only
REM   run_hw_live.bat COM12          -> Build + Flash + Monitor on COM12
REM   run_hw_live.bat monitor COM12  -> Monitor only on COM12
REM ============================================================================

set "IDF_TOOLS_PATH=C:\ESP_IDF\Env"
set "IDF_PATH=C:\ESP_IDF\Env\frameworks\esp-idf-v5.4.3"

call "%IDF_TOOLS_PATH%\idf_cmd_init.bat"
if errorlevel 1 exit /b %errorlevel%

cd /d "%~dp0"

set "BUILD_DIR=build_hw_live"
set "SDKCFG=sdkconfig.hw_live.gen"
set "DEFAULTS=sdkconfig.defaults;sdkconfig.hw_live"

if "%~1"=="" (
    echo [KxWatch] Building HW Live firmware into %BUILD_DIR%...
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
echo [KxWatch] Building, Flashing & Monitoring HW Live firmware on %PORT%...
echo [Tip] Press s=Start/Stop Sleep ^| y=Force Sync ^| l=List .kxb ^| a=SOS MQTT ^| t=Status
idf.py -B "%BUILD_DIR%" -D "SDKCONFIG=%SDKCFG%" -D "SDKCONFIG_DEFAULTS=%DEFAULTS%" -p "%PORT%" flash monitor
endlocal
