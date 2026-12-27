# dustinc

Системный язык с синтаксисом в стиле Python. Версия 0.30: компилятор на C++20,
который переводит `.dust` в своё промежуточное представление MIR, из него в C99 и
собирает компилятором C.

## Сборка (Windows)

    cmake -S . -B build -G "Visual Studio 17 2022" -A x64
    cmake --build build --config Release

## Использование

    build\Release\dustinc.exe run    examples\basics.dust
    build\Release\dustinc.exe build  examples\basics.dust -o basics.exe
    build\Release\dustinc.exe check  examples\basics.dust
    build\Release\dustinc.exe emit-c examples\basics.dust -o basics.c
    build\Release\dustinc.exe emit-mir examples\basics.dust

Нужен C-компилятор: на Windows берётся clang, если установлен, иначе `gcc`; другой задаётся `--cc` или
переменной `DUSTINC_CC` (поддерживаются компиляторы с флагами gcc/clang).

Без операционной системы (объектный файл, см. SPEC.md):

    build\Release\dustinc.exe build kernel.dust --freestanding --cc xtensa-esp32s3-elf-gcc

Прошивки для ESP32-S3: [docs/ESP32.md](docs/ESP32.md).

Пример из двух модулей:

    build\Release\dustinc.exe run examples\geometry\main.dust

## Тесты

    python tests\run_tests.py

Проверено на Windows 11: MSVC 19.44 (компилятор) и MinGW GCC 6.3 (сгенерированный C).
Ветка для Linux/macOS в `src/main.cpp` написана, но не проверялась.

Архитектура: [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md). Описание языка: [docs/SPEC.md](docs/SPEC.md). Грамматика: [docs/GRAMMAR.md](docs/GRAMMAR.md). Библиотека: [docs/STDLIB.md](docs/STDLIB.md). План: [docs/ROADMAP.md](docs/ROADMAP.md).

## Бэкенд LLVM

    build\Release\dustinc.exe run examples\basics.dust --backend llvm
    build\Release\dustinc.exe emit-llvm examples\basics.dust

Нужен clang (проверено с LLVM 23.1.7, Windows x86-64). Функции программы переводятся
из MIR в LLVM IR, runtime остаётся на C и компилируется тем же clang.
`--freestanding` и `emit-c` с этим бэкендом не работают. Тесты прогоняют программы
через оба бэкенда, если clang найден.

## Бэкенд Cranelift

    cargo build --release --manifest-path backend\cranelift\Cargo.toml
    build\Release\dustinc.exe run examples\basics.dust --backend cranelift

Нужны `cargo` (один раз, чтобы собрать `dustinc-clif`) и clang: он компилирует
runtime на C и связывает программу. `emit-clif` показывает Cranelift IR. Проверено
только на Windows x86-64. `--freestanding` и `emit-c` с ним не работают.

## Графика

    build\Release\dustinc.exe run examples\gfx\triangle.dust --sdk sdk\gfx

Модуль `gfx` (`sdk/gfx`): окно, треугольники, шейдеры GLSL, клавиши, чтение пикселей.
Только Windows с драйвером OpenGL 3.3. Vulkan и DirectX пока нет.

### Игра «Светлячки»

    build\Release\dustinc.exe run examples\game\fireflies.dust --sdk sdk\gfx

Ловите светлячков банкой и уклоняйтесь от капель. Мышь или стрелки, пробел — заново,
Escape — выход. Правила лежат в `examples/game/world.dust` и проверяются тестами.
В `gfx` есть также мышь, пиксельные текстуры, заданные буквами, картинки из файлов и
текст; звук — в модуле `sound`. См. [docs/STDLIB.md](docs/STDLIB.md).

3D (камера, свет, модели `.obj`):

    build\Release\dustinc.exe run examples\gfx\scene3d.dust --sdk sdk\gfx

## ARM (STM32)

    python tools\stm32.py test

Прошивка для ARM Cortex-M3, пока только в QEMU: см. [docs/ARM.md](docs/ARM.md).

## Linux

    cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
    cmake --build build
    ./build/dustinc run examples/hello.dust

Нужны g++, cmake; для `--backend llvm` — clang. Проверено на Ubuntu 26.04 x86-64:
компилятор, стандартная библиотека, потоки, файлы и сеть. **Не работают на Linux:**
графика и звук (`sdk/gfx` написан для Windows); бэкенд Cranelift не проверялся.
`python tools/linux.py test` копирует проект на Linux по SSH и прогоняет тесты.

## Android

    python tools/android.py run examples/hello.dust
    python tools/android.py install examples/game/fireflies.dust

Консольные программы и приложения с графикой, касаниями и звуком; проверено на
одном телефоне (ARM64). Подробности: [docs/ANDROID.md](docs/ANDROID.md).

## Компилятор C, скорость и ошибки

На Windows берётся clang, если он установлен, иначе gcc (для `--debug` и
`--freestanding` — всегда gcc). Другой компилятор: `--cc` или `DUSTINC_CC`.
Переполнение целых со знаком останавливает программу с номером строки.
Сравнение с Rust и Python: `python bench/run.py`, `python bench/qa.py`.

Поиск ошибок в самом компиляторе:

    python tools/fuzz.py broken 5000     # испорченные программы: компилятор не должен падать
    python tools/fuzz.py accepted 4000   # то, что он принял, должно собираться
    python tools/fuzz.py random 300      # три бэкенда должны считать так же, как Python
    python tools/fuzz.py rich 500        # то же для классов, замыканий, потоков, enum
    python3 tools/sanitize.py            # Linux: тесты под AddressSanitizer и UBSan
    python3 tools/sanitize.py 250 5      # Linux: случайные программы под ними же

## Проекты и пакеты

    build\Release\dustinc.exe new hello      # папка hello: dustinc.project и main.dust
    dustinc run hello                         # или: cd hello, затем dustinc run

Игра запускается так: `dustinc run examples\game`. Готовые файлы проекта лежат в его
папке `build`. Формат `dustinc.project`:

    name = app                 # обязательно
    version = 1.0.0            # необязательно, вида X.Y.Z
    main = main.dust           # по умолчанию main.dust
    depend = ../shapes         # другой пакет на диске: папка с dustinc.project
    depend = ../shapes@1.2.0   # то же, но только если у shapes именно эта version
    depend = https://example.com/shapes.git@v1.2.0  # пакет из сети (git), см. ниже
    sdk = ../../sdk/gfx        # папка модулей и C-файлов, как --sdk
    link = opengl32            # библиотека, как --link
    backend = c                # c, llvm или cranelift

Пути считаются от папки этого файла. `sdk`, `link` и `depend` пакета действуют и на
того, кто от него зависит. Модули ищутся сначала рядом с главным файлом, потом в
`sdk` и `depend` по порядку; одинаковые имена не различаются — берётся первое.

`depend` на URL (с `://`, либо вида `git@host:...`) скачивается через git в кэш
(`%LOCALAPPDATA%\dustinc\packages` в Windows, иначе `$XDG_CACHE_HOME` или
`~/.cache/dustinc/packages`) и используется оттуда при следующих сборках без
повторного скачивания. `@рев` после URL — ветка, тег или коммит (нужен именно
git, не просто сеть); без `@рев` берётся основная ветка. `@версия` после пути на
диске — не git-ревизия, а проверка: у зависимости должна быть ровно такая
`version` в её собственном dustinc.project, иначе сборка не начнётся. Полноценного
реестра пакетов и файла-замка версий пока нет — это точный путь или URL и, по
желанию, точная версия или ревизия.

## Отладка

    build\Release\dustinc.exe build examples\basics.dust --debug -o basics.exe
    gdb basics.exe
    (gdb) break basics.dust:5
    (gdb) run
    (gdb) print v_x          # переменная x из программы

`--debug` отключает оптимизацию и помечает код строками `.dust`. Переменная `x`
называется `v_x` (следующая `x` в той же функции — `v_x_2`), поле структуры —
`m_x`, функция `f` — `f_f`. Временные значения компилятора называются `l0`, `l1`…
Только бэкенд C; проверено с gcc 6.3 и gdb 7.6.1.

## Потоки

    task = spawn work(10)
    print(task.join())

Правила и ограничения: [docs/SPEC.md](docs/SPEC.md#потоки).

    jobs: Channel<int> = Channel()      # каналы: send, receive(inout x), close

## Сеть

    build\Release\dustinc.exe run examples\net\server.dust    # http://127.0.0.1:8080

TCP и UDP в модуле `std.net`, см. [docs/STDLIB.md](docs/STDLIB.md).

## VS Code

Расширение в `tools/vscode` даёт подсветку, ошибки во время набора, дополнение,
описание при наведении, переход к определению (F12) и список объявлений.

Установить: скопируйте папку и перезапустите VS Code.

    xcopy /E /I /Y tools\vscode %USERPROFILE%\.vscode\extensions\dustinc.dustinc-0.25.0

Нужен собранный компилятор: расширение берёт `build\Release\dustinc.exe` над
открытым файлом; для файлов вне проекта укажите путь в настройке
`dustinc.compiler`. В папках, которым вы не доверяете (Restricted Mode), оно
выключено, потому что запускает найденный там компилятор.

Чего оно не умеет: не знает тип значения перед точкой (после `x.` предлагает все
методы из файла), не переименовывает и не форматирует. Проверяется
командой `python tools\vscode_test.py`.

## Ядро

    python tools\kernel.py run

Ядро x86 с драйверами в QEMU, см. [docs/KERNEL.md](docs/KERNEL.md).

## Ошибки

Компилятор показывает все найденные ошибки типов и владения сразу (до 20). По одной
остаются: ошибки синтаксиса, ошибки в объявлениях (типы параметров, полей,
импорты) и проверка потоков — пока такая ошибка есть, дальше проверка не идёт.
