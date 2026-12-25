@echo off
rem Host tests for components/lamp_core with MSVC: builds every lamp_core/*.c, every
rem shared/components/olp_frame/*.c and every test_apps/lamp_core/main/test_*.c, then runs them.
rem Exit code 0 = all tests passed.
setlocal
set HERE=%~dp0
for %%i in ("%HERE%..\..") do set FW=%%~fi
for %%i in ("%FW%\..\..\..\shared\components\olp_frame") do set OF=%%~fi
set OUT=%HERE%build
set U=%IDF_PATH%\components\unity\unity\src
if "%IDF_PATH%"=="" set U=C:\esp\v6.0.1\esp-idf\components\unity\unity\src
set VCVARS=C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat

if not exist "%U%\unity.c" (echo Unity not found: %U% & exit /b 1)
set "PATH=%PATH%;%ProgramFiles(x86)%\Microsoft Visual Studio\Installer"
where cl >nul 2>nul || call "%VCVARS%" >nul || (echo MSVC not found & exit /b 1)
if not exist "%OUT%" mkdir "%OUT%"
del /q "%OUT%\*.obj" 2>nul

for %%f in ("%FW%\components\lamp_core\*.c") do (
    cl /nologo /W4 /WX /std:c11 /c /I"%FW%\components\lamp_core\include" /Fo"%OUT%\\" "%%f" >"%OUT%\cl.log" || (type "%OUT%\cl.log" & exit /b 1)
)
for %%f in ("%OF%\*.c") do (
    cl /nologo /W4 /WX /std:c11 /c /I"%OF%\include" /Fo"%OUT%\\" "%%f" >"%OUT%\cl.log" || (type "%OUT%\cl.log" & exit /b 1)
)
cl /nologo /W3 /c /I"%U%" /Fo"%OUT%\\" "%U%\unity.c" >"%OUT%\cl.log" || (type "%OUT%\cl.log" & exit /b 1)
for %%f in ("%FW%\test_apps\lamp_core\main\test_*.c") do (
    cl /nologo /W3 /std:c++20 /EHsc /TP /c /I"%HERE%." /I"%U%" /I"%FW%\components\lamp_core\include" /I"%OF%\include" /FIhost_unity.h /Fo"%OUT%\test_%%~nf.obj" "%%f" >"%OUT%\cl.log" || (type "%OUT%\cl.log" & exit /b 1)
)
cl /nologo /W3 /std:c++20 /EHsc /c /I"%HERE%." /I"%U%" /Fo"%OUT%\\" "%HERE%host_runner.cpp" >"%OUT%\cl.log" || (type "%OUT%\cl.log" & exit /b 1)
link /nologo /OUT:"%OUT%\host_tests.exe" "%OUT%\*.obj" >"%OUT%\cl.log" || (type "%OUT%\cl.log" & exit /b 1)

"%OUT%\host_tests.exe"
exit /b %ERRORLEVEL%
