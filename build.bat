@echo off
setlocal
cd /d "%~dp0"
for /f "usebackq delims=" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -property installationPath`) do set "VS=%%i"
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
rc /nologo /fo apolo.res apolo.rc || exit /b 1
cl /nologo /utf-8 /std:c++17 /W3 /sdl /guard:cf /O1 /GL /Gy /GR- /EHsc /MT /DUNICODE /D_UNICODE apolo.cpp apolo.res ^
  /link /LTCG /OPT:REF /OPT:ICF /guard:cf /DYNAMICBASE /NXCOMPAT /HIGHENTROPYVA /CETCOMPAT /DEPENDENTLOADFLAG:0x800 ^
  /MANIFEST:EMBED /MANIFESTUAC:"level='asInvoker' uiAccess='false'" /SUBSYSTEM:WINDOWS /OUT:Apolo.exe ^
  user32.lib gdi32.lib shell32.lib ole32.lib advapi32.lib dwmapi.lib d2d1.lib dwrite.lib version.lib
set ERR=%ERRORLEVEL%
del apolo.obj apolo.res 2>nul
exit /b %ERR%
