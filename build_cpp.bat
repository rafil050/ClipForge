@echo off
setlocal
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
if errorlevel 1 exit /b 1

if not exist build\cpp mkdir build\cpp
rc /nologo /fo build\cpp\clipforge.res src\clipforge.rc
if errorlevel 1 exit /b 1

cl /nologo /std:c++17 /EHsc /utf-8 /O2 /W4 /MT /DUNICODE /D_UNICODE ^
   /I src /I third_party\webview2\build\native\include ^
   /Fo:build\cpp\ /Fe:ClipForge.exe ^
   src\main.cpp src\clipforge_core.cpp src\publish_browser.cpp src\history.cpp build\cpp\clipforge.res ^
   /link /SUBSYSTEM:WINDOWS ^
   third_party\webview2\build\native\x64\WebView2LoaderStatic.lib ^
   user32.lib gdi32.lib comctl32.lib comdlg32.lib shell32.lib ole32.lib ^
   uxtheme.lib winhttp.lib dwmapi.lib advapi32.lib version.lib shlwapi.lib
if errorlevel 1 exit /b 1

echo Built ClipForge.exe successfully.
