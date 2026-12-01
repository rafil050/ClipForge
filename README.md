# ClipForge

Нативное настольное приложение на **C++17 (Win32 API + WebView2 + FFmpeg)** для автоматического поиска моментов и нарезки клипов (YouTube Shorts 9:16 и YouTube 16:9) на Windows.

## Возможности

- **Локальные файлы и ссылки**: MP4, MOV, MKV, WebM, AVI, M4V, а также загрузка по ссылкам с YouTube и Twitch (`yt-dlp` + `deno`).
- **Умный поиск моментов**:
  - по сменам сцен (`ffmpeg` scene detection);
  - по пикам громкости звука (`astats` RMS dB — удобно для стримов и подкастов);
  - настройка длины клипа (`15с`, `22с`, `30с`, `60с`) и чувствительности.
- **Редактор фрагментов**: изменение границ, добавление вручную, удаление, предпросмотр через `ffplay`.
- **Экспорт**:
  - **Shorts 9:16** (обрезка по центру или **размытый фон** без потери краёв);
  - **YouTube 16:9**;
  - **Быстро (копия)** — мгновенная нарезка без перекодирования (`-c copy`).
- **Встроенный браузер публикации (WebView2)**: вход в YouTube Studio / TikTok / VK Клипы с сохранением сессии и передачей готовых MP4-клипов на страницу загрузки.

## Установка (для пользователей)

Скачайте `ClipForge-Setup.exe` из раздела **Releases** и запустите установщик — `FFmpeg`, `yt-dlp` и `deno` уже включены в комплект.

> Примечание: для некоторых роликов на YouTube может потребоваться файл `cookies.txt` рядом с `ClipForge.exe`.

## Сборка из исходников (для разработчиков)

Требования:
- Windows 10/11 (x64)
- Visual Studio 2022 Build Tools (MSVC C++17, Windows SDK)
- [Microsoft.Web.WebView2](https://www.nuget.org/packages/Microsoft.Web.WebView2) в `third_party\webview2\`
- Для запуска и сборки установщика: `ffmpeg.exe`, `ffprobe.exe`, `ffplay.exe`, `yt-dlp.exe`, `deno.exe` в папке `bin\` и **Inno Setup 6**.

Сборка приложения:
```bat
build_cpp.bat
```

Запуск юнит-тестов:
```bat
cl /nologo /std:c++17 /EHsc /utf-8 /W4 /MT /I src /Fo:build\cpp\ /Fe:build\cpp\test_clipforge.exe tests\test_clipforge.cpp src\clipforge_core.cpp winhttp.lib
build\cpp\test_clipforge.exe
```

## Лицензия

Проект распространяется под открытой лицензией [MIT](LICENSE).
