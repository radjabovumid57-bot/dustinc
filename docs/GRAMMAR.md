# Грамматика dustinc 0.6

Описывает то, что принимают `src/lexer.cpp` и `src/parser.cpp`. EBNF:
`?` — необязательно, `*` — повтор, `|` — выбор, `"..."` — текст как есть.

## Лексика
- Файл в UTF-8, BOM допускается. Комментарий: от `#` до конца строки.
- `NEWLINE`, `INDENT`, `DEDENT` строятся по отступам. Отступ только пробелами.
  Пустые строки и строки из одного комментария не учитываются.
- Внутри `()` и `[]` перенос строки и отступы игнорируются. Внутри `<>` — нет.
- `NAME`: латинская буква или `_`, затем буквы, цифры, `_`.
- `INT`: `123`, `0xFF`, `0b101`, разделитель `_`. `FLOAT`: `1.5`, `2e-3`.
- `STRING`: `"..."` с `\n \t \r \" \\`.

Зарезервированы: `function struct class enum constant if elif else while for in
return break continue pass and or not true false match case extern import unsafe
inout take self trait`.

## Модуль
    module      = ( function | struct | enum | trait | extern | import | statement )* EOF
    import      = "import" NAME ("." NAME)* NEWLINE
    function    = "function" NAME type_params? "(" params? ")" ("->" type)? block
    params      = param ("," param)* ","?
    param       = ("inout" | "take")? NAME ":" type
    struct      = ("struct" | "class") NAME type_params? ":" NEWLINE
                  INDENT (param NEWLINE | method)+ DEDENT
    method      = "function" NAME "(" (self ("," param)* | params)? ")" ("->" type)? block
    self        = "inout"? "self"
    enum        = "enum" NAME type_params? ":" NEWLINE INDENT variant+ DEDENT
    variant     = NAME ("(" params? ")")? NEWLINE
    extern      = "extern" STRING ":" NEWLINE
                  INDENT ("function" NAME "(" params? ")" ("->" type)? NEWLINE)+ DEDENT
    type_params = "<" type_param ("," type_param)* ">"
    type_param  = NAME (":" bound ("+" bound)*)?
    bound       = NAME ("." NAME)?
    trait       = "trait" NAME ":" NEWLINE INDENT signature+ DEDENT
    signature   = "function" NAME "(" (self ("," param)* | params)? ")" ("->" type)? NEWLINE

У поля `struct` и `enum` слова `inout` и `take` запрещены. У метода и функции C не может
быть своих `type_params`.

## Типы
    type      = "[" type ";" expr "]" | NAME ("." NAME)? type_args?
    type_args = "<" type ("," type)* ">"

`>>` в конце вложенных аргументов закрывает два списка.

## Команды
    block     = ":" NEWLINE INDENT statement+ DEDENT
    statement = if | while | for | match | unsafe | simple NEWLINE
    if        = "if" expr block ("elif" expr block)* ("else" block)?
    while     = "while" expr block
    for       = "for" NAME "in" expr [ ".." expr ] block
    unsafe    = "unsafe" block
    match     = "match" expr ":" NEWLINE INDENT case+ DEDENT
    case      = "case" pattern block
    pattern   = "_" | "-"? INT | NAME ("." NAME)? ("(" (NAME ("," NAME)* ","?)? ")")?
    simple    = "return" expr? | "break" | "continue" | "pass"
              | "constant" NAME (":" type)? "=" expr
              | expr ":" type "=" expr
              | expr assign_op expr
              | expr
    assign_op = "=" | "+=" | "-=" | "*=" | "/=" | "%=" | "&=" | "|=" | "^=" | "<<=" | ">>="

## Выражения (от слабых к сильным)
    expr       = or
    or         = and ("or" and)*
    and        = not ("and" not)*
    not        = "not" not | comparison
    comparison = bit_or (("==" | "!=" | "<" | ">" | "<=" | ">=") bit_or)?
    bit_or     = bit_xor ("|" bit_xor)*
    bit_xor    = bit_and ("^" bit_and)*
    bit_and    = shift ("&" shift)*
    shift      = sum (("<<" | ">>") sum)*
    sum        = product (("+" | "-") product)*
    product    = unary (("*" | "/" | "%") unary)*
    unary      = ("-" | "~") unary | postfix
    postfix    = primary ("[" expr "]" | "." NAME ("(" args? ")")?)*
    primary    = INT | FLOAT | STRING | "true" | "false" | "self" | "(" expr ")"
               | "[" (expr ";" expr | expr ("," expr)* ","?)? "]"
               | NAME ("(" args? ")")?
    args       = arg ("," arg)* ","?
    arg        = (NAME "=")? ("take" | "inout")? expr

`self` допустим только внутри метода. Аргументы типов в выражениях не пишутся
(`f<int>(x)` — ошибка): компилятор выводит их сам.

Вложенность ограничена 200 уровнями.
