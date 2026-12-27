# dustinc на Android

    python tools/android.py run examples/hello.dust                  # консольная программа
    python tools/android.py install examples/game/fireflies.dust     # приложение с окном
    python tools/android.py install examples/gfx/scene3d.dust --landscape
    python tools/android.py test          # консольные тесты на телефоне
    python tools/android.py test-gfx      # тесты графики (ставятся и удаляются)

Нужны Android NDK, build-tools и платформа из Android SDK, Java (есть в Android
Studio) и телефон с отладкой по USB. На Xiaomi для установки нужно ещё включить
«Установка через USB». Gradle и Java-код не нужны. APK: `build/android/<имя>.apk`.

## Приложения
Программа использует `sdk/gfx`, тот же код работает и на Windows.

| Windows | Android |
|---|---|
| окно | весь экран, картинка программы по центру с сохранением пропорций |
| мышь | палец |
| Escape | жест или кнопка «Назад» |
| клавиши | только подключённая клавиатура — давайте управление и касанием |
| OpenGL 3.3, `#version 330` | OpenGL ES 3.0 (строка версии заменяется) |

`--assets папка` кладёт в APK картинки, звуки и модели; программа открывает их
по обычному имени файла. `print` и ошибки видны в `adb logcat -s dustinc`.

## Что проверено
На Redmi Note 14 (Android 16, ARM64): 82 консольные проверки, 3 теста графики,
игра и 3D-сцена запускаются и рисуют. **Не проверено:** звук на слух, долгая
игра, сворачивание и поворот, другие телефоны. Только ARM64, Android 8 и новее.
Подпись отладочная: для Google Play нужна своя подпись и формат AAB.
