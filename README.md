# BeatSampler (VST3 for FL Studio)

## Get the .vst3 without installing anything
1. Upload this whole folder to a GitHub repository (including .github, Source, tests).
2. Actions tab -> "Build VST3 (Windows)". The build first runs DSP tests (bpm, key, slicing, pitch),
   then builds the plugin. Wait ~10-15 min.
3. Download the artifact "BeatSampler-VST3-Windows" (BeatSampler.vst3 + yt-dlp.exe).
4. Copy BeatSampler.vst3 to C:\Program Files\Common Files\VST3\
5. Put yt-dlp.exe and ffmpeg.exe into Music\BeatSampler\bin (ffmpeg from ffmpeg.org).
6. FL Studio: Options -> Manage plugins -> Find plugins.

## Local build
Visual Studio 2022 (Desktop C++), CMake, Git -> run build.bat

## Checks that are built in
- tests/core_tests.cpp: bpm 72..175, key (A minor / C major / D major), slice count, pitch +-12 st
  (frequency, level, length) - run automatically in CI (ctest)
- error messages in the plugin: missing yt-dlp/ffmpeg, bad link, unreadable file, too short file
- tests/playback_tests.cpp: continuous playback while the UI lock is held, de-clicked playback and loops,
  sample-accurate MIDI triggers and duration after a host sample-rate change
- project reload -> sample is restored from its path

## Разделение на дорожки

1. Один раз запустите `Setup-Stems.cmd` из распакованного архива. Нужен Python 3.12 x64.
   Установка скачивает CPU-движок и модель в `Music\BeatSampler\stems-engine`.
   После установки разделение работает локально.
2. Загрузите семпл и нажмите **separate stems**. Можно продолжать его слушать, пока идёт расчёт.
3. Через **stems** загрузите результат в BeatSampler или откройте папку WAV.
   Модель выделяет вокал, бас, ударные и остальные инструменты вместе.
   Инструментал складывается из трёх дорожек без вокала. Также доступны миксы без баса,
   ударных или остальных инструментов. Исходный семпл остаётся на диске.
