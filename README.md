# NoiseAnd Android

Экспериментальное нативное шумоподавление микрофона Android на основе [fast-dpdfnet](https://github.com/suyash-singh101/fast-dpdfnet) и [Ceva DPDFNet](https://huggingface.co/Ceva-IP/DPDFNet).

**Статус: разработка.** C++-движок собран и проверен на физическом ARM64-телефоне. Zygisk-прототип и диагностический APK собраны; внедрение в приложения ещё не активировано и не проверено. AIDL-интеграция аудиосервиса находится в работе. Это пока не готовый универсальный фильтр для всех приложений и сотовых звонков.

## Что уже работает

- C++17: анализ/синтез STFT через KissFFT, нормализация признаков, рекуррентные состояния и ONNX Runtime C++.
- Обработка по 40 мс, 16 кГц, один CPU-поток; ожидание потоков ORT с вращением CPU отключено.
- INT8-веса около 2,8 МиБ; FP32-вариант для сравнения.
- Сохранение числа сэмплов при произвольных размерах чтения; преобразование частоты 8–96 кГц. Многоканальный вход сводится в моно, очищенная речь дублируется по каналам.
- Никакого фонового захвата, сети или сохранения микрофонных записей в движке.
- Zygisk-прототип перехватывает четыре JNI-метода Java `AudioRecord.read`: byte[], short[], float[] и DirectByteBuffer. При ошибке обработки исходный буфер сохраняется.
- Проверка экспорта против оригинальной модели; проверка C++ против Python; точное совпадение при разбиении потока разными блоками для 10 комбинаций частоты/каналов.

## Замеры на телефоне

Android 17, Qualcomm SM8850, ARM64. ONNX Runtime Android **1.22.0**. Синтетически ускоренная обработка файла и чтение в реальном времени дают разные результаты из-за частоты CPU и планировщика.

| Режим | INT8 | FP32 |
|---|---:|---:|
| Обработка без пауз, CPU относительно одного ядра | 2,58% | 3,10% |
| Блоки каждые 40 мс, CPU относительно одного ядра | 16,83% | 12,57% |
| Реальное время, p95 вычислений на блок | 9,53 мс | 9,36 мс |
| Реальное время, максимальный блок | 13,66 мс | 38,44 мс |

Это короткие отдельные измерения, а не строгий сравнительный энергетический эксперимент. **Расход батареи в %/час ещё не измерялся.** Числа не включают полный системный путь будущего эффекта. Дополнительная задержка буферизации — 40 мс, к ней добавляются задержки модели, преобразования частоты и Android.

Экспорт FP32: максимальная ошибка относительно исходной модели на проверенном фрагменте `2.38e-7`. C++/Python: около 114 дБ SNR для FP32 и 64 дБ для INT8. Это показатели численного совпадения, а не качества подавления шума.

## Ограничения текущего прототипа

Zygisk-путь охватывает Java AudioRecord. `MediaRecorder`, прямой native AAudio/OpenSL ES, MMAP и сотовый uplink этим способом не охвачены. Приложения из denylist пропускаются. Системные UID и system_server не модифицируются. Реальная работа в сторонних приложениях пока не проверена.

Гарнитура должна предоставлять Android входной микрофон; для Bluetooth нужен маршрут SCO/HFP либо LE Audio. A2DP сам по себе микрофон не предоставляет. Подтверждена только запись со встроенного микрофона диагностическим приложением без включённого модуля; обработка гарнитуры пока не проверена.

ONNX Runtime 1.23.2 на этом устройстве падал с SIGILL: путь SME выбирал инструкции SME2. Использована проверенная сборка 1.22.0; никаких исправлений прошивки или отключения SELinux для этого не требуется.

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

cmake -S . -B build/android \
  -DCMAKE_TOOLCHAIN_FILE="$ANDROID_NDK_HOME/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-29 \
  -DANDROID_STL=c++_static -DCMAKE_BUILD_TYPE=Release
cmake --build build/android
```

Для `noise-bench` нужны библиотека `jni/arm64-v8a/libonnxruntime.so` из Maven AAR `com.microsoft.onnxruntime:onnxruntime-android:1.22.0` и модель. Веса и исполняемые артефакты не включены в git.

```sh
noise-bench /path/libonnxruntime.so fast_int8.onnx input.f32 output.f32 5
# Отрицательное число повторов включает паузы для реального времени:
noise-bench /path/libonnxruntime.so fast_int8.onnx input.f32 output.f32 -3
```

Диагностическое приложение собирается `tools/build_probe.sh` при заданных `JAVA_HOME` и `ANDROID_SDK_ROOT` (build-tools 34.0.0, android-34). Оно не сохраняет и не отправляет звук.

## Лицензии

Собственный код — Apache-2.0. fast-dpdfnet и Ceva DPDFNet — Apache-2.0; KissFFT — BSD-3-Clause; ONNX Runtime — MIT с уведомлениями третьих сторон. Zygisk API header содержит собственное разрешение на использование. AOSP FMQ — Apache-2.0; совместимые shim-заголовки и первоначальная FMQ-обвязка взяты из [DolbySoundMod](https://github.com/davnozdu/DolbySoundMod), commit `2cf742ad2a78129653117fe426e37234e22920a6`. См. `LICENSE`, `licenses/`, комментарии в исходниках и лицензии upstream.
