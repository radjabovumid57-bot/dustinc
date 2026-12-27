# ESP32-S3 (N16R8)

**Состояние:** прошивки четырёх примеров собираются в ESP-IDF 6.1.1.
На плате они ещё не запускались.

## Сборка
В консоли с активированным ESP-IDF:

    python tools\\esp32.py examples\\esp32s3\\blink.dust

Проект создаётся в `build\\esp32\\blink`. Скрипт ничего не прошивает; команду для
прошивки он печатает в конце.

## Как устроено
`.dust` -> C (`dustinc emit-c --sdk sdk\\esp32`) -> компонент ESP-IDF. Программа
запускается из `app_main`, поэтому `print` (консоль) и `List<T>` работают.
Остановка программы (`panic`) вызывает `abort`: чип перезагружается.
Стек `app_main` увеличен до 8 КБ: большие массивы на нём не поместятся.

## Модули (`sdk/esp32`)
| Модуль | Функции |
|--------|---------|
| `gpio` | `output(pin)`, `input(pin, pull_up)`, `write(pin, level)`, `read(pin)` |
| `time` | `sleep_ms(ms)`, `micros()` |
| `uart` | `open(port, tx, rx, baud)`, `write_byte`, `write_text`, `read_byte(port, timeout_ms)` |
| `i2c`  | `open(sda, scl, hz)`, `probe(address)`, `write_register`, `read_register` |
| `spi`  | `open(mosi, miso, sclk, cs, hz)`, `transfer_byte` |

Функции возвращают 0 при успехе, чтение возвращает байт или -1. Открыть можно одну
шину I2C и одно устройство SPI. Передачи буферов, прерываний, DMA, Wi-Fi и
Bluetooth пока нет.

## Примеры (`examples/esp32s3`)
`blink` (внешний светодиод на GPIO2), `uart_echo` (TX 17, RX 18), `i2c_scan`
(SDA 8, SCL 9), `spi_loopback` (соединить GPIO11 и GPIO13).
