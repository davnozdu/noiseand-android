# NoiseAnd Android

Экспериментальное нативное шумоподавление микрофона Android на основе [fast-dpdfnet](https://github.com/suyash-singh101/fast-dpdfnet) и [Ceva DPDFNet](https://huggingface.co/Ceva-IP/DPDFNet).

**Статус: рабочий Zygisk-модуль (0.2.1; на телефоне проверялась 0.2.0, исправления 0.2.1 проверены только на хосте и сборкой под arm64).** Эффект встроен в `AudioRecord.read` через Zygisk и проверен на физическом ARM64-телефоне (Android 17, Qualcomm SM8850): встроенный микрофон обрабатывается в реальном времени, звук не пропадает, `bypass=0`. Диагностический APK проходит все четыре режима чтения (16 кГц short, 48 кГц byte, 44,1 кГц float, VOICE_COMMUNICATION). Это не универсальный фильтр: `MediaRecorder`, native AAudio/OpenSL ES и сотовый uplink не охвачены.

## Что работает

- C++17: анализ/синтез STFT через KissFFT, нормализация признаков, рекуррентные состояния и ONNX Runtime C++.
- Обработка по 40 мс, 16 кГц, один CPU-поток; ожидание потоков ORT с вращением CPU отключено.
- Модель `fast_fp32.onnx` (~8,3 МиБ) выбрана как рабочая: в замерах реального времени она дешевле INT8 (12,57% против 16,83% одного ядра при блоках по 40 мс) и без потерь квантования. INT8 (~2,8 МиБ) остаётся для сравнения и для устройств с малым объёмом памяти — кладётся в модуль как `models/active.onnx`.
- Сохранение числа сэмплов при произвольных размерах чтения, в том числе когда чтение разрывает многоканальный кадр; преобразование частоты 8–96 кГц. Фаза ресемплера считается точной рациональной арифметикой, поэтому многочасовые записи не дрейфуют. Многоканальный вход сводится в моно, очищенная речь дублируется по каналам.
- Никакого фонового захвата, сети или сохранения микрофонных записей в движке.
- Zygisk-модуль перехватывает четыре JNI-метода Java `AudioRecord.read`: byte[], short[], float[] и DirectByteBuffer, а также `native_start`/`native_stop`/`native_release`/`native_finalize` для жизненного цикла потока. При ошибке обработки исходный буфер сохраняется.
- ONNX Runtime загружается, а сессия ORT создаётся только когда приложение впервые начинает запись, в фоновом потоке и один раз на процесс; все записи процесса делят одну сессию (у каждой свои буферы и рекуррентное состояние).
- Параметры записи читаются через публичные геттеры `AudioRecord` (`getSampleRate`, `getChannelCount`, `getAudioSource`, `getAudioFormat`), а не через приватные поля: на Android 17 поле `mChannelCount` удалено. `getFormat()` с API 23 возвращает объект `AudioFormat`, а не int; поле `mAudioFormat` используется только если `getAudioFormat()` не найден.
- Проверка экспорта против оригинальной модели; проверка C++ против Python; точное совпадение при разбиении потока разными блоками (включая разрыв кадров) для 10 комбинаций частоты/каналов; баланс очереди задержки на 6 часов записи для 8–96 кГц (`noise-resampler-test`).

## Замеры на телефоне

Android 17, Qualcomm SM8850, ARM64. ONNX Runtime Android **1.22.0**. Синтетически ускоренная обработка файла и чтение в реальном времени дают разные результаты из-за частоты CPU и планировщика.

| Режим | INT8 | FP32 |
|---|---:|---:|
| Обработка без пауз, CPU относительно одного ядра | 2,58% | 3,10% |
| Блоки каждые 40 мс, CPU относительно одного ядра | 16,83% | 12,57% |
| Реальное время, p95 вычислений на блок | 9,53 мс | 9,36 мс |
| Реальное время, максимальный блок | 13,66 мс | 38,44 мс |

Это короткие отдельные измерения, а не строгий сравнительный энергетический эксперимент. **Расход батареи в %/час ещё не измерялся.** Движок работает только пока приложение читает микрофон; в покое CPU не потребляет. Дополнительная задержка буферизации — 40 мс, к ней добавляются задержки модели, преобразования частоты и Android. Первая запись в процессе запускает загрузку ORT и создание сессии (единицы сотен миллисекунд, один раз на процесс). Если `startRecording` вызван из рабочего потока, он ждёт загрузку до старта записи — звук не теряется. С главного потока ожидания нет (чтобы не было подвисаний/ANR): до окончания загрузки звук идёт без обработки, затем обработка включается с одноразовым разрывом ~40 мс.

Экспорт FP32: максимальная ошибка относительно исходной модели на проверенном фрагменте `2.38e-7`. C++/Python: около 114 дБ SNR для FP32 и 64 дБ для INT8. Это показатели численного совпадения, а не качества подавления шума.

## Ограничения

Zygisk-путь охватывает Java `AudioRecord`. `MediaRecorder`, прямой native AAudio/OpenSL ES, MMAP и сотовый uplink этим способом не охвачены. Приложения с UID < 10000 (системные и system_server) пропускаются.

KernelSU Next с включённым `kernel_umount` (по умолчанию) отдаёт Zygisk флаг `PROCESS_ON_DENYLIST` почти для всех приложений. Это про скрытие монтирований модуля, а не про инъекцию, и модуль этот флаг намеренно игнорирует — иначе он отключался бы везде.

Гарнитура должна предоставлять Android входной микрофон; для Bluetooth нужен маршрут SCO/HFP либо LE Audio. A2DP сам по себе микрофон не предоставляет. Проводная и Bluetooth-гарнитура идут через те же вызовы `AudioRecord.read`, что и встроенный микрофон, поэтому для них включён тот же путь; отдельно на живой гарнитуре ещё не проверялось — в диагностическом приложении есть кнопка «Проверить микрофон гарнитуры».

ONNX Runtime 1.23.2 на этом устройстве падал с SIGILL: путь SME выбирал инструкции SME2. Использована проверенная сборка 1.22.0; никаких исправлений прошивки или отключения SELinux для этого не требуется.

## Почему не AIDL-эффект

В параллель делалась замена системного NS-эффекта: библиотека с uuid `1d97bb0b-9e2f-4403-9ae3-58c2554306f8` (слот `libqcomvoiceprocessing.so` в `/vendor/lib64/soundfx`) подменялась bind-mount'ом через staging-каталог в `/data`, с пробросом stock AEC в исходную библиотеку и SELinux-правилами для memfd (код в `native/aidl_effect.cpp`, `native/aidl_test.cpp`, `module/` этого не содержит). Эффект открывался и стартовал в `audiohalservice`, ошибок очередей не было — но **обработано 0 сэмплов**: на Android 13+ `RecordThread::addEffectChain_l` даёт входным цепочкам `nullptr` в in/out буфер и только синхронизирует состояние эффекта в HAL; сам звук проходит через DSP в вендорном HAL, а не через FMQ. Программный эффект на входе таким путём данных не получает, поэтому ветка закрыта, а исходники оставлены для экспериментов на устройствах, где входные цепочки отдают буферы.

## Исходники и сборка

```sh
git clone --recurse-submodules https://github.com/davnozdu/noiseand-android.git
cd noiseand-android
```

`upstream/` закреплён на конкретном коммите fast-dpdfnet. `tools/export_models.py` адаптирует имена свёрток и упакованные grouped-linear веса текущего Ceva baseline, не изменяя численные веса.

Для экспорта нужны Python, numpy, onnx, torch, onnxruntime, onnxscript (версии используемого окружения — в `requirements-export.txt`). Исходные веса: `https://huggingface.co/Ceva-IP/DPDFNet/resolve/dd6818d00f50c836fed43a6243ebe49116de5964/onnx/baseline.onnx`, сохранить как `models/dpdfnet_baseline.onnx`. SHA-256: `371d26182aff0e1e0d31354e24c81f79cd57458f5a7dd003fc10a7ebf64255e0`.

```sh
python tools/export_models.py
cmake -S . -B build/host -DCMAKE_BUILD_TYPE=Release
cmake --build build/host
python tests/check_native.py build/host/noise-bench /path/to/libonnxruntime.dylib

# Zygisk-библиотека и zip модуля (пути внутри модуля см. native/zygisk.cpp):
#   zygisk/arm64-v8a.so, lib/libonnxruntime.so, models/active.onnx
ANDROID_NDK_HOME=/path/to/ndk ./tools/build_module.sh
# Другая модель (по умолчанию models/fast_fp32.onnx):
ACTIVE_MODEL=models/fast_int8.onnx ./tools/build_module.sh
```

`build_module.sh` кладёт готовый архив в `artifacts/NoiseAnd-<version>.zip`; ставится через KernelSU (`ksud module install ...`) и перезагрузку. Модуль требует включённый Zygisk (на тесте — NeoZygisk). Для `noise-bench` нужны библиотека `jni/arm64-v8a/libonnxruntime.so` из Maven AAR `com.microsoft.onnxruntime:onnxruntime-android:1.22.0` (в модуле — как `module/lib/libonnxruntime.so`) и модель. Веса и исполняемые артефакты не включены в git.

```sh
noise-bench /path/libonnxruntime.so fast_int8.onnx input.f32 output.f32 5
# Отрицательное число повторов включает паузы для реального времени:
noise-bench /path/libonnxruntime.so fast_int8.onnx input.f32 output.f32 -3
```

Диагностическое приложение собирается `tools/build_probe.sh` при заданных `JAVA_HOME` и `ANDROID_SDK_ROOT` (build-tools 34.0.0, android-34). Оно не сохраняет и не отправляет звук. Управление из shell: `am start -n com.davnozdu.noiseand.probe/.ProbeActivity --ez autotest true` (добавить `--ez headset true` для гарнитуры). Проверка модуля в логах: `adb logcat -s NoiseAnd:I` — строки `Hooks installed`, `Capture ready`, `Capture finished ... bypass=0`.

## Лицензии

Собственный код — Apache-2.0. fast-dpdfnet и Ceva DPDFNet — Apache-2.0; KissFFT — BSD-3-Clause; ONNX Runtime — MIT с уведомлениями третьих сторон. Zygisk API header содержит собственное разрешение на использование. AOSP FMQ — Apache-2.0; совместимые shim-заголовки и первоначальная FMQ-обвязка взяты из [DolbySoundMod](https://github.com/davnozdu/DolbySoundMod), commit `2cf742ad2a78129653117fe426e37234e22920a6`. См. `LICENSE`, `licenses/`, комментарии в исходниках и лицензии upstream.
