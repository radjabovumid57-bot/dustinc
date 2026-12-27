"""Random programs that use the larger parts of the language, with the output
Python says they must give. Used by `tools/fuzz.py rich` and tools/sanitize.py.

Every feature returns (declarations, lines of its function, expected lines).
Names end in the number of the part, so parts do not collide.
"""
import copy
import random


def word(rng):
    return rng.choice(["a", "bb", "ccc", "dust", "x" * 20, "", "мир", "q1"])


def quoted(text):
    return '"' + text + '"'


def size(text):
    return len(text.encode("utf-8"))  # len() of a str counts bytes


def heap(rng, n):
    """Lists of lists of strings: moves, clones, replacing, popping, every way out of a loop."""
    decls = f"""
struct Bag{n}:
    name: str
    items: List<str>

function fresh{n}(count: int) -> List<str>:
    out: List<str> = List()
    for i in 0..count:
        out.push("f" + str(i))
    return out

function first_of{n}(rows: List<List<str>>, wanted: int) -> str:
    for row in rows:
        for text in row:
            if len(text) == wanted:
                return text.clone()
    return "none"
"""
    body = ["grid: List<List<str>> = List()", f'bag = Bag{n}(name = "b", items = List())']
    out = []
    grid, bag = [], {"name": "b", "items": []}

    def show():
        body.extend(["line = \"\"", "for row in grid:", "    for text in row:",
                     "        line += text + \",\"", "    line += \";\"",
                     "print(line, len(grid), bag.name, len(bag.items))"])
        line = "".join("".join(t + "," for t in row) + ";" for row in grid)
        out.append(f"{line} {len(grid)} {bag['name']} {len(bag['items'])}")

    for step in range(rng.randint(8, 25)):
        op = rng.randrange(14)
        if op == 0 or not grid:
            count = rng.randint(0, 3)
            body.append(f"grid.push(fresh{n}({count}))")
            grid.append([f"f{i}" for i in range(count)])
        elif op == 1:
            body.append("grid.pop()")
            grid.pop()
        elif op == 2:
            body.extend([f"r{step} = grid.pop()", f'r{step}.push("p" + str({step}))',
                         f"grid.push(r{step})"])
            row = grid.pop()
            row.append(f"p{step}")
            grid.append(row)
        elif op == 3:
            at, new = rng.randrange(len(grid)), word(rng)
            body.append(f"grid[{at}].push({quoted(new)} + str({step}))")
            grid[at].append(new + str(step))
        elif op == 4:
            at = rng.randrange(len(grid))
            if grid[at]:
                k, new = rng.randrange(len(grid[at])), word(rng)
                body.append(f"grid[{at}][{k}] = {quoted(new)} + \"!\"")
                grid[at][k] = new + "!"
        elif op == 5:
            a, b = rng.randrange(len(grid)), rng.randrange(len(grid))
            body.append(f"grid.push(grid[{a}].clone())")
            grid.append(list(grid[a]))
            body.append(f"grid[{b}] = grid[{a}].clone()")
            grid[b] = list(grid[a])
        elif op == 6:
            at = rng.randrange(len(grid))
            body.append(f"bag.items = grid[{at}].clone()")
            bag["items"] = list(grid[at])
        elif op == 7:
            new = word(rng)
            body.append(f"bag.name = bag.name + {quoted(new)}")
            bag["name"] += new
        elif op == 8:
            body.extend([f"moved{step} = bag", f'bag = Bag{n}(name = moved{step}.name + "m", '
                                               f"items = moved{step}.items.clone())"])
            bag = {"name": bag["name"] + "m", "items": list(bag["items"])}
        elif op == 9:
            wanted = rng.randint(0, 5)
            body.append(f"print(first_of{n}(grid, {wanted}))")
            out.append(next((t for row in grid for t in row if size(t) == wanted), "none"))
        elif op == 10:
            limit = rng.randint(0, 4)
            body.extend([f"seen{step} = \"\"", f"for text in fresh{n}({limit} + 2):",
                         "    if text == \"f1\":", "        continue",
                         f"    if text == \"f{limit}\":", "        break",
                         f"    seen{step} += text + str(len(bag.items))", f"print(seen{step})"])
            seen = ""
            for i in range(limit + 2):
                if i == 1:
                    continue
                if i == limit:
                    break
                seen += f"f{i}" + str(len(bag["items"]))
            out.append(seen)
        elif op == 11:
            flag = rng.randrange(2)
            body.extend([f"kept{step} = fresh{n}(2)", f"if len(grid) % 2 == {flag}:",
                         f"    grid.push(kept{step})", f"    kept{step} = fresh{n}(1)",
                         "else:", f"    kept{step}.push(\"e\")", f"print(len(kept{step}))"])
            if len(grid) % 2 == flag:
                grid.append(["f0", "f1"])
                out.append("1")
            else:
                out.append("3")
        elif op == 12:
            body.append("grid = grid.clone()")
        else:
            show()
    show()
    return decls, body, out


def objects(rng, n):
    """A class, a trait, a generic function and a generic class."""
    k = rng.randint(2, 9)
    decls = f"""
trait Value{n}:
    function value() -> int

class Count{n}:
    total: int
    log: List<str>

    function add(amount: int):
        self.total += amount
        self.log.push("+" + str(amount))

    function cut():
        self.total = self.total % 1000
        if len(self.log) > 0:
            self.log.pop()

    function twice(amount: int):
        self.add(amount)
        self.add(amount)

    function value() -> int:
        return self.total * {k} + len(self.log)

struct Dot{n}:
    x: int

    function value(self) -> int:
        return self.x + {k}

class Holder{n}<T: Value{n}>:
    item: T

    function value() -> int:
        return self.item.value() + 1

function sum{n}<T: Value{n}>(items: List<T>) -> int:
    total = 0
    for item in items:
        total += item.value()
    return total
"""
    body = [f"all: List<Count{n}> = List()", f"dots: List<Dot{n}> = List()",
            f"c = Count{n}(total = 0, log = List())"]
    out = []
    state, stored, dots = [0, []], [], []

    def value(s):
        return s[0] * k + len(s[1])

    for step in range(rng.randint(6, 18)):
        op, v = rng.randrange(7), rng.randint(0, 50)
        if op == 0:
            body.append(f"c.add({v})")
            state[0] += v
            state[1].append(f"+{v}")
        elif op == 1:
            body.append("c.cut()")
            state[0] %= 1000
            if state[1]:
                state[1].pop()
        elif op == 2:
            body.append(f"c.twice({v})")
            state[0] += 2 * v
            state[1] += [f"+{v}"] * 2
        elif op == 3:
            body.append("all.push(c.clone())")
            stored.append(copy.deepcopy(state))
        elif op == 4:
            body.append(f"dots.push(Dot{n}(x = {v}))")
            dots.append(v)
        elif op == 5:
            body.extend([f"h{step} = Holder{n}(item = c.clone())", f"h{step}.item.add(1)",
                         f"print(h{step}.value(), c.value())"])
            held = [state[0] + 1, state[1] + ["+1"]]
            out.append(f"{value(held) + 1} {value(state)}")
        else:
            body.append(f"print(sum{n}(all), sum{n}(dots), Holder{n}(item = Dot{n}(x = {v})).value())")
            out.append(f"{sum(map(value, stored))} {sum(d + k for d in dots)} {v + k + 1}")
    body.append(f"print(sum{n}(all), sum{n}(dots), c.value())")
    out.append(f"{sum(map(value, stored))} {sum(d + k for d in dots)} {value(state)}")
    body.extend(["for entry in c.log:", "    print(entry)"])
    out.extend(state[1])
    return decls, body, out


def closures(rng, n):
    """Functions without a name, keeping copies of what they captured."""
    decls = f"""
function make{n}(k: int, tag: str) -> function(int) -> str:
    return function(x: int) -> str: tag + str(x * k)

function run{n}(fs: List<function(int) -> str>, x: int) -> str:
    out = ""
    for f in fs:
        out += f(x) + ";"
    return out
"""
    body = [f"fs: List<function(int) -> str> = List()", "k = 1", 'tag = "t"']
    out = []
    fs, k, tag = [], 1, "t"

    def closure(k, tag):
        return lambda x: tag + str(x * k)

    for step in range(rng.randint(5, 15)):
        op, v = rng.randrange(6), rng.randint(0, 20)
        if op == 0:
            body.append("fs.push(function(x: int) -> str: tag + str(x * k))")
            fs.append(closure(k, tag))
        elif op == 1:
            text = word(rng)
            body.append(f"fs.push(make{n}(k + {v}, tag + {quoted(text)}))")
            fs.append(closure(k + v, tag + text))
        elif op == 2:
            body.append(f"k = {v}")
            k = v
        elif op == 3:
            text = word(rng)
            body.append(f"tag = tag + {quoted(text)}")
            tag += text
        elif op == 4:
            body.append("fs = fs.clone()")
        else:
            body.append(f"print(run{n}(fs, {v}))")
            out.append("".join(f(v) + ";" for f in fs))
    body.append(f"print(run{n}(fs, 3))")
    out.append("".join(f(3) + ";" for f in fs))
    return decls, body, out


def threads(rng, n):
    """Threads that own lists, channels, results joined in any order."""
    workers = rng.randint(1, 6)
    count = rng.randint(0, 200)
    decls = f"""
struct Result{n}:
    name: str
    parts: List<str>

function work{n}(take numbers: List<int>, name: str) -> Result{n}:
    parts: List<str> = List()
    for x in numbers:
        parts.push(str(x * 3))
    return Result{n}(name = name + "!", parts = parts)

function produce{n}(out: Channel<str>, from: int, to: int):
    for i in from..to:
        out.send("m" + str(i))

function consume{n}(input: Channel<str>) -> int:
    total = 0
    text = ""
    while input.receive(inout text):
        total += len(text)
    return total
"""
    body = [f"tasks: List<Task<Result{n}>> = List()", f"for w in 0..{workers}:",
            "    numbers: List<int> = List()", "    for i in 0..w * 3:",
            "        numbers.push(w + i)",
            f'    tasks.push(spawn work{n}(take numbers, "w" + str(w)))',
            "while len(tasks) > 0:", "    task = tasks.pop()", "    done = task.join()",
            '    line = done.name', "    for part in done.parts:", '        line += "," + part',
            "    print(line)"]
    out = [f"w{w}!" + "".join(f",{(w + i) * 3}" for i in range(w * 3))
           for w in reversed(range(workers))]
    body.extend(["messages: Channel<str> = Channel()",
                 f"reader = spawn consume{n}(messages)",
                 f"one = spawn produce{n}(messages, 0, {count})",
                 f"two = spawn produce{n}(messages, {count}, {count * 2})",
                 "one.join()", "two.join()", "messages.close()", "print(reader.join())",
                 # sent and never received: must still be freed
                 "lost: Channel<List<str>> = Channel()", 'lost.send(["l" + str(1), "m"])'])
    out.append(str(sum(len(f"m{i}") for i in range(count * 2))))
    return decls, body, out


def choices(rng, n):
    """Enums that own memory, in lists, matched and copied."""
    decls = f"""
enum Item{n}:
    Text(value: str)
    Numbers(values: List<int>, label: str)
    Empty

function show{n}(item: Item{n}) -> str:
    match item:
        case Text(v):
            return "T" + v
        case Numbers(values, label):
            total = 0
            for x in values:
                total += x
            return label + str(total)
        case Empty:
            return "-"
"""
    body = [f"items: List<Item{n}> = List()"]
    out = []
    items = []

    def show(item):
        if item[0] == "T":
            return "T" + item[1]
        if item[0] == "N":
            return item[2] + str(sum(item[1]))
        return "-"

    for step in range(rng.randint(5, 16)):
        op = rng.randrange(7) if items else rng.randrange(3)
        if op == 0:
            text = word(rng)
            body.append(f"items.push(Item{n}.Text({quoted(text)} + \".\"))")
            items.append(("T", text + "."))
        elif op == 1:
            values = [rng.randint(0, 99) for _ in range(rng.randint(1, 4))]
            label = word(rng)
            body.append(f"items.push(Item{n}.Numbers(values = {values}, label = {quoted(label)}))")
            items.append(("N", values, label))
        elif op == 2:
            body.append(f"items.push(Item{n}.Empty)")
            items.append(("E",))
        elif op == 3:
            at = rng.randrange(len(items))
            body.append(f"print(show{n}(items[{at}]))")
            out.append(show(items[at]))
        elif op == 4:
            a, b = rng.randrange(len(items)), rng.randrange(len(items))
            body.append(f"items[{a}] = items[{b}].clone()")
            items[a] = items[b]
        elif op == 5:
            at = rng.randrange(len(items))
            body.extend([f"match items[{at}]:", "    case Text(v):", f"        print(v + \"?\")",
                         "    case Numbers(values, _):", "        for x in values:",
                         "            print(x)", "    case _:", "        print(\"none\")"])
            item = items[at]
            if item[0] == "T":
                out.append(item[1] + "?")
            elif item[0] == "N":
                out.extend(str(x) for x in item[1])
            else:
                out.append("none")
        else:
            body.append("items.pop()")
            items.pop()
    body.extend(["for item in items:", f"    print(show{n}(item))"])
    out.extend(show(i) for i in items)
    return decls, body, out


FEATURES = [heap, objects, closures, threads, choices]


def program(rng):
    """(source, expected output)"""
    picked = [rng.choice(FEATURES) for _ in range(rng.randint(1, 4))]
    decls, parts, calls, expected = [], [], [], []
    for n, feature in enumerate(picked):
        top, body, out = feature(rng, n)
        decls.append(top)
        parts.append("\n".join([f"function part{n}():"] + ["    " + line for line in body]))
        calls.append(f"    part{n}()")
        expected += out
    source = "\n".join(decls) + "\n" + "\n\n".join(parts) + "\n\nfunction main():\n"
    source += "\n".join(calls) + "\n"
    return source, "".join(line + "\n" for line in expected)


if __name__ == "__main__":
    print(program(random.Random(1))[0])
