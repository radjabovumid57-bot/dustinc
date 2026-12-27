# Стандартная библиотека

Подключается через `import std.имя`; обращение по последней части: `strings.trim(x)`.
Компилятор ищет `std` сначала рядом с вашей программой, затем рядом с собой.

## Встроено в язык
| Функция | Что делает |
|---------|------------|
| `input()`, `input("Имя: ")` | строка с клавиатуры; `""` в конце ввода |
| `hash(x)` | `u64` от целого, `bool` или `str` |
| `chr(byte)` | строка из одного байта |
| `s.byte(i)` | байт `u8` по номеру |
| `s.slice(a, b)` | байты с `a` до `b` (не включая) |
| `s.find(part)` | номер первого вхождения или -1 |
| `x.clone()` | копия значения любого типа |

Своя функция с именем `input`, `hash` или `chr` заменяет встроенную.
Позиции в строках считаются в байтах UTF-8: русская буква занимает два.

## std.core
`Option<T>`: `Some(value)` или `Nothing`.

## std.strings
`starts_with`, `ends_with`, `contains`, `trim`, `split`, `join`, `replace`,
`repeat`, `upper`, `lower` (только латиница), `parse_int -> Option<int>`.

## std.map
    import std.map

    ages: map.Map<str, int> = map.new()
    ages.set("Alex", 25)
    print(ages.get_or("Alex", 0), ages.has("Sam"), ages.size())

`set`, `has`, `get -> Option<V>`, `get_or`, `remove`, `all_keys`, `size`.
Ключи: целые, `bool`, `str`. `get` и `get_or` возвращают копию значения.
Порядок ключей не сохраняется.

## std.files
`read -> Option<str>`, `read_lines -> Option<List<str>>`, `write`, `append`
(возвращают `bool`). Пути в UTF-8. Для текстовых файлов.

## std.io
`read_line() -> Option<str>`: `Nothing`, когда ввод закончился.

## std.math
`PI`, `sqrt`, `pow`, `sin`, `cos`, `floor`, `ceil`, `min`, `max`.

## Ограничения
Файлы и ввод проверены на Windows; ввод русских букв с клавиатуры в консоли
автоматически не тестируется (проверен ввод через перенаправление). Сети, папок,
времени и сортировки пока нет. В `--freestanding` доступны только `hash`,
`s.byte` и `s.find`.

## std.net — TCP
    listener = net.listen(8080)        # только с этого компьютера; -1 при ошибке
    listener = net.listen_public(8080) # из всей сети
    c = net.accept(listener)           # ждёт подключения
    c = net.connect("example.com", 80)
    net.send(c, text)                  # весь текст; false, если связь оборвалась
    match net.receive(c):              # до 4096 байт; Nothing — соединение закрыто
        case Some(text): ...
    net.close(c)

Соединение — это число, его можно передать потоку или в `Channel<int>`. Закрывать
его нужно самому и один раз: номер может достаться новому соединению. `receive`
может вернуть часть сообщения, в том числе разрезать букву UTF-8 пополам: собирайте
всё в строку, потом разбирайте. TLS (HTTPS) нет.

Чтобы молчащий клиент не занимал поток, спросите перед `accept` и `receive`:

    if net.ready(c, 5000):          # ждёт не дольше 5 секунд; 0 — только посмотреть
        match net.receive(c): ...
    c = net.connect_within("example.com", 80, 3000)

`send` ограничения по времени не имеет.

### UDP: отдельные сообщения, для игр
    server = net.udp_public(9000)           # net.udp(port) — только этот компьютер
    client = net.udp_client()
    to = net.peer("192.168.1.10", 9000)
    net.send_to(client, to, "ход 5")        # до 4096 байт
    match net.receive_from(server):
        case Some(message):
            net.send_to(server, message.peer, "принято")
        case Nothing:
            pass

Сообщение может потеряться, прийти дважды или не по порядку. Отвечает на него тот,
кто может подделать адрес отправителя: не доверяйте `peer` как доказательству, кто
пишет. Читайте каждый сокет из одного потока. Закрывается `net.close`. Проверено только на Windows. Пример веб-сервера:
`examples/net/server.dust`. Для `emit-c` рядом нужен `std/net.c`.

## gfx: картинки и текст (`--sdk sdk/gfx`, только Windows)
    picture = gfx.image("hero.png")     # PNG, JPG, BMP, GIF до 4096×4096; 0 — не прочитан
    gfx.width_of(picture), gfx.height_of(picture)
    gfx.sprite(picture, x, y, w, h)
    gfx.text("Привет", x, y, 24, 1.0, 1.0, 1.0)   # левый верхний угол, высота в пикселях
    gfx.text_width("Привет", 24)                  # ширина в пикселях

Картинки читает Windows (GDI+), текст она же рисует шрифтом Segoe UI, поэтому
русский и другие алфавиты работают. Одна строка за вызов, выбрать другой шрифт
нельзя. Пиксели картинок не сглаживаются (удобно для пиксель-арта). Путь к файлу
считается от папки, из которой запущена программа.

## sound: звук (`--sdk sdk/gfx`, только Windows)
    beep = sound.tone(880.0, 0.1)       # частота, секунды
    music = sound.load("theme.wav")     # WAV, 8 или 16 бит; 0 — не прочитан
    sound.play(beep, 0.5)               # громкость от 0 до 1
    v = sound.play_loop(music, 0.3)
    sound.stop(v)
    sound.stop_all()

До 16 звуков одновременно. MP3 и OGG не читаются. Вызывайте из одного потока.

## gfx3d: трёхмерная графика (`--sdk sdk/gfx`, только Windows)
Открывается то же окно `gfx`. Ось x вправо, y вверх, z к зрителю; углы в радианах.

    cube = gfx3d.cube(1.0, 0.5, 0.0)          # сторона 1; цвет r, g, b
    ball = gfx3d.ball(24, 0.3, 0.5, 1.0)      # диаметр 1
    ground = gfx3d.floor(10.0, 0.2, 0.4, 0.3)
    model = gfx3d.load("car.obj", 0.8, 0.8, 0.8)   # 0 — не прочитана
    gfx3d.camera(0.0, 2.0, 5.0, 0.0, 0.0, 0.0)     # откуда и куда смотрим
    gfx3d.light(0.4, 0.8, 0.6, 0.3)           # направление на свет и яркость тени
    gfx3d.draw(cube, x, y, z)
    gfx3d.draw_turned(cube, x, y, z, turn_x, turn_y, turn_z, scale)

Свою фигуру задают `gfx3d.triangle(...)` (углы против часовой стрелки, если смотреть
снаружи) или `gfx3d.vertex(...)` с нормалью, затем `gfx3d.mesh()`. Модели создают
один раз и рисуют каждый кадр; не больше 1024. 2D, нарисованное после 3D, ложится
поверх. Из `.obj` читаются вершины, нормали и грани; материалы и текстуры — нет.
Теней от предметов и текстур на 3D нет. Пример: `examples/gfx/scene3d.dust`.
