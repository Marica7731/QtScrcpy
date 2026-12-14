@echo off

echo=
echo=
echo ---------------------------------------------------------------
echo check ENV
echo ---------------------------------------------------------------

:: 从环境变量获取必要参数
:: example: D:\Program Files (x86)\Microsoft Visual Studio\2019\Professional\VC\Auxiliary\Build\vcvarsall.bat
:: set vcvarsall="%ENV_VCVARSALL%"

:: example: D:\Qt\Qt5.12.5\5.12.5
:: echo ENV_VCVARSALL %ENV_VCVARSALL%
echo ENV_QT_PATH %ENV_QT_PATH%

:: 获取脚本绝对路径
set script_path=%~dp0
for %%I in ("%~dp0check_camera_scene_test_runtime.ps1") do set "camera_scene_runtime_check_script=%%~fI"
:: 进入脚本所在目录,因为这会影响脚本中执行的程序的工作目录
set old_cd=%cd%
cd /d %~dp0

:: 启动参数声明
set cpu_mode=x86
set build_mode=RelWithDebInfo
set errno=1

echo=
echo=
echo ---------------------------------------------------------------
echo check build param[Debug/Release/MinSizeRel/RelWithDebInfo]
echo ---------------------------------------------------------------

:: 编译参数检查
if "%1"=="Debug" (    
    goto build_mode_ok
)
if "%1"=="Release" (    
    goto build_mode_ok
)
if "%1"=="MinSizeRel" (    
    goto build_mode_ok
)
if "%1"=="RelWithDebInfo" (
    goto build_mode_ok
)
echo error: unknown build mode -- %1
goto return
:build_mode_ok

set build_mode=%1
set cmake_vs_build_mode=Win32
set qt_cmake_path=%ENV_QT_PATH%\msvc2019\lib\cmake\Qt5

if /i "%2"=="x86" (
    set cpu_mode=x86
    set cmake_vs_build_mode=Win32
    set qt_cmake_path=%ENV_QT_PATH%\msvc2019\lib\cmake\Qt5
)
if /i "%2"=="x64" (
    set cpu_mode=x64
    set cmake_vs_build_mode=x64
    set qt_cmake_path=%ENV_QT_PATH%\msvc2019_64\lib\cmake\Qt5
)

if defined ENV_VCVARSALL call "%ENV_VCVARSALL%" %cpu_mode%
if errorlevel 1 (
    echo "Visual Studio build environment initialization failed"
    goto return
)

:: Keep the runner's system and MSVC runtime paths while making Qt DLLs
:: available to CTest executables located outside Qt's bin directory.
set "qt_bin_path="
if defined QT_ROOT_DIR set "qt_bin_path=%QT_ROOT_DIR%\bin"
if not exist "%qt_bin_path%" (
    if /i "%cpu_mode%"=="x64" (
        set qt_bin_path=%ENV_QT_PATH%\msvc2019_64\bin
    ) else (
        set qt_bin_path=%ENV_QT_PATH%\msvc2019\bin
    )
)
if exist "%qt_bin_path%" (
    set "PATH=%qt_bin_path%;%PATH%"
)

:: 提示
echo current build mode: %build_mode% %cpu_mode%
echo qt cmake path: %qt_cmake_path%

echo=
echo=
echo ---------------------------------------------------------------
echo begin cmake build
echo ---------------------------------------------------------------

:: 删除输出目录
set output_path=%script_path%..\..\output
if exist %output_path% (          
    rmdir /q /s %output_path%
)
:: 删除临时目录
set temp_path=%script_path%..\build_temp
if exist %temp_path% (          
    rmdir /q /s %temp_path%
)
md %temp_path%
cd %temp_path%

set cmake_params=-DCMAKE_PREFIX_PATH=%qt_cmake_path% -DCMAKE_BUILD_TYPE=%build_mode% -DQT_SCRCPY_ENABLE_TESTS=ON -G "Visual Studio 17 2022" -A %cmake_vs_build_mode%
echo cmake params: %cmake_params%

cmake %cmake_params% ../..
if not %errorlevel%==0 (
    echo "cmake failed"
    goto return
)

cmake --build . --config %build_mode% -j8
if not %errorlevel%==0 (
    echo "cmake build failed"
    goto return
)

set "camera_scene_test_dir=%temp_path%\QtScrcpy\camera-scene-smoke"
set "camera_scene_test_exe=%camera_scene_test_dir%\QtScrcpyCameraSceneTests.exe"
set "qt_deploy=%qt_bin_path%\windeployqt.exe"
if not exist "%qt_deploy%" (
    echo "windeployqt not found: %qt_deploy%"
    goto return
)
"%qt_deploy%" --compiler-runtime --no-translations --dir "%camera_scene_test_dir%" "%camera_scene_test_exe%"
if not %errorlevel%==0 (
    echo "Camera scene test runtime deployment failed"
    goto return
)

set "msvc_crt_dir=%VCToolsRedistDir%x64\Microsoft.VC143.CRT"
if not exist "%msvc_crt_dir%\vcruntime140.dll" (
    echo "MSVC runtime files not found: %msvc_crt_dir%"
    goto return
)
copy /y "%msvc_crt_dir%\*.dll" "%camera_scene_test_dir%\" >nul
if not %errorlevel%==0 (
    echo "MSVC runtime deployment failed"
    goto return
)
echo "Camera scene test runtime directory: %camera_scene_test_dir%"
dir /s /b "%camera_scene_test_dir%"
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%camera_scene_runtime_check_script%" -RuntimeDirectory "%camera_scene_test_dir%" -Executable "%camera_scene_test_exe%"
if not %errorlevel%==0 (
    echo "Camera scene test runtime has unresolved imports"
    goto return
)

ctest --test-dir . -C %build_mode% --output-on-failure --timeout 90
if not %errorlevel%==0 (
    echo "Camera scene regression tests failed"
    goto return
)

echo=
echo=
echo ---------------------------------------------------------------
echo finish!!!
echo ---------------------------------------------------------------

set errno=0

:return
cd %old_cd%
exit /B %errno%
