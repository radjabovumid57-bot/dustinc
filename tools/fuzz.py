"""Looks for bugs in the compiler with programs nobody would write.

    python tools/fuzz.py broken 3000     # damaged programs: it must not crash
    python tools/fuzz.py accepted 3000   # damaged programs that are still accepted
                                         # must build with every backend
    python tools/fuzz.py random 200      # random programs: every backend must
                                         # compute what Python computes
    python tools/fuzz.py rich 300        # the same for classes, traits, closures,
                                         # threads, enums and lists that own memory
The seed is printed; give it as a third argument to repeat a run.
"""
import concurrent.futures
import os
import pathlib
import random
import re
import shutil
import subprocess
import sys
import tempfile

import fuzz_rich

root = pathlib.Path(__file__).resolve().parent.parent
EXE = ".exe" if os.name == "nt" else ""
dustinc = str(root / "build" / ("Release" if os.name == "nt" else "") / ("dustinc" + EXE))
keep = root / "build" / "fuzz"

# ---- damaged programs ----

WORDS = ["(", ")", "[", "]", ":", ",", ".", "=", "+", "-", "*", "->", "..", "<", ">", "==",
         "for", "in", "if", "else", "elif", "while", "match", "case", "function", "struct",
         "enum", "class", "return", "break", "take", "inout", "spawn", "unsafe", "extern",
         "import", "constant", "List", "int", "str", "u8", "self", "x", "a", "0", "1",
         "99999999999999999999", "\"", "'", "#", "\\\\", "\t", "    ", "\n", "_", "Ptr", "asm"]


def damage(source, rng):
    for _ in range(rng.randint(1, 4)):
        lines = source.split("\n")
        choice = rng.randrange(8)
        at = rng.randrange(len(lines))
        if choice == 0:
            del lines[at]
        elif choice == 1:
            lines.insert(at, lines[rng.randrange(len(lines))])
        elif choice == 2:
            other = rng.randrange(len(lines))
            lines[at], lines[other] = lines[other], lines[at]
        elif choice == 3:
            lines[at] = "    " + lines[at] if rng.random() < 0.5 else lines[at][4:]
        source = "\n".join(lines)
        if choice >= 4 and source:
            names = re.findall(r"[A-Za-z_]\w*|\d+|\S|\s", source)
            where = rng.randrange(len(names))
            if choice == 4:
                del names[where]
            elif choice == 5:
                names.insert(where, rng.choice(WORDS))
            elif choice == 6:
                names[where] = rng.choice(names)
            else:
                names[where] = rng.choice(WORDS)
            source = "".join(names)
        if not source:
            source = rng.choice(WORDS)
    return source


def broken(count, seed, folder):
    corpus = [p.read_text(encoding="utf-8") for d in ("tests", "examples", "std", "sdk")
              for p in sorted((root / d).rglob("*.dust"))]
    bad = []

    def one(number):
        rng = random.Random(seed * 1000003 + number)
        work = folder / f"{number % 16}"
        source = damage(rng.choice(corpus), rng)
        file = folder / f"case{number}.dust"
        file.write_text(source, encoding="utf-8", newline="\n")
        try:
            r = subprocess.run([dustinc, "check", file.name], cwd=folder, capture_output=True,
                               timeout=20)
            # 0: still a good program. 1: refused with a message. Anything else is a bug.
            if r.returncode not in (0, 1) or (r.returncode == 1 and b"error" not in r.stderr):
                bad.append((number, f"exit {r.returncode}", source))
        except subprocess.TimeoutExpired:
            bad.append((number, "does not finish", source))
        file.unlink()

    with concurrent.futures.ThreadPoolExecutor(8) as pool:
        list(pool.map(one, range(count)))
    return bad


def accepted(count, seed, folder):
    corpus = [p.read_text(encoding="utf-8") for d in ("tests", "examples")
              for p in sorted((root / d).rglob("*.dust"))]
    bad = []
    built = [0]

    def one(number):
        rng = random.Random(seed * 1000003 + number)
        source = damage(rng.choice(corpus), rng)
        work = folder / str(number)
        work.mkdir()
        (work / "p.dust").write_text(source, encoding="utf-8", newline="\n")
        check = subprocess.run([dustinc, "check", "p.dust"], cwd=work, capture_output=True,
                               timeout=30)
        if check.returncode == 0 and re.search(r"^function main\(", source, re.M):
            built[0] += 1
            for name, options in (("c", []), ("llvm", ["--backend", "llvm"]),
                                  ("cranelift", ["--backend", "cranelift"])):
                r = subprocess.run([dustinc, "build", "p.dust", "-o", str(work / (name + EXE)),
                                    *options], cwd=work, capture_output=True, encoding="utf-8",
                                   errors="replace", timeout=300)
                # A missing C function is the programmer's mistake, not the compiler's.
                if (r.returncode != 0 and "extern" not in source
                        and "not available with the Cranelift" not in r.stderr):
                    bad.append((number, f"{name}: accepted but does not build\n"
                                        f"{r.stderr[:500]}", source))
                    break
        shutil.rmtree(work, ignore_errors=True)

    with concurrent.futures.ThreadPoolExecutor(6) as pool:
        list(pool.map(one, range(count)))
    print(f"{built[0]} of them were still accepted and were built")
    return bad


# ---- random programs ----

LOW, HIGH = -(1 << 63), (1 << 63) - 1


class Overflow(Exception):
    pass


def checked(value):
    if not LOW <= value <= HIGH:
        raise Overflow
    return value


def trunc_div(a, b):
    q = abs(a) // abs(b)
    return q if (a < 0) == (b < 0) else -q


def expression(rng, names, depth):
    """(text in dustinc, function computing it from the variables)"""
    if depth > 2 or rng.random() < 0.35:
        if names and rng.random() < 0.6:
            name = rng.choice(names)
            return name, lambda env, n=name: env[n]
        number = rng.choice([0, 1, 2, 3, 7, 10, 100, 12345, 1000000007])
        return str(number), lambda env, v=number: v
    op = rng.choice(["+", "-", "*", "/", "%"])
    left, f = expression(rng, names, depth + 1)
    right, g = expression(rng, names, depth + 1)
    if op in "/%":
        # a divisor from 1 to 97, so that nothing is divided by zero
        right = f"(({right}) % 97 * (({right}) % 97) % 97 + 1)"
        g = (lambda h: lambda env: (lambda r: checked(r * r) % 97 + 1)(
            h(env) - trunc_div(h(env), 97) * 97))(g)

    def run(env, f=f, g=g, op=op):
        a, b = f(env), g(env)
        if op == "+":
            return checked(a + b)
        if op == "-":
            return checked(a - b)
        if op == "*":
            return checked(a * b)
        return trunc_div(a, b) if op == "/" else a - trunc_div(a, b) * b

    return f"({left} {op} {right})", run


def condition(rng, names):
    op = rng.choice(["<", "<=", ">", ">=", "==", "!="])
    left, f = expression(rng, names, 2)
    right, g = expression(rng, names, 2)
    test = {"<": int.__lt__, "<=": int.__le__, ">": int.__gt__, ">=": int.__ge__,
            "==": int.__eq__, "!=": int.__ne__}[op]
    return f"{left} {op} {right}", lambda env: test(f(env), g(env))


def statements(rng, names, indent, depth):
    """(lines, function that runs them)"""
    lines, actions = [], []
    pad = "    " * indent
    for _ in range(rng.randint(1, 4)):
        kind = rng.randrange(7 if depth < 2 else 3)
        if kind == 0:
            name = rng.choice(names)
            text, f = expression(rng, names, 0)
            op = rng.choice(["=", "+=", "-="])
            lines.append(f"{pad}{name} {op} {text}")

            def act(env, out, name=name, f=f, op=op):
                v = f(env)
                env[name] = v if op == "=" else checked(env[name] + v if op == "+=" else env[name] - v)

            actions.append(act)
        elif kind == 1:
            text, f = expression(rng, names, 0)
            lines.append(f"{pad}print({text})")
            actions.append(lambda env, out, f=f: out.append(str(f(env))))
        elif kind == 2:
            text, f = expression(rng, names, 1)
            lines.append(f"{pad}items.push({text})")
            actions.append(lambda env, out, f=f: env["items"].append(f(env)))
        elif kind == 3:
            test, f = condition(rng, names)
            a_lines, a = statements(rng, names, indent + 1, depth + 1)
            b_lines, b = statements(rng, names, indent + 1, depth + 1)
            lines += [f"{pad}if {test}:", *a_lines, f"{pad}else:", *b_lines]
            actions.append(lambda env, out, f=f, a=a, b=b: (a if f(env) else b)(env, out))
        elif kind == 4:
            count = rng.randint(0, 5)
            a_lines, a = statements(rng, names, indent + 1, depth + 1)
            lines += [f"{pad}for i{depth} in 0..{count}:", *a_lines]

            def act(env, out, a=a, count=count):
                for _ in range(count):
                    a(env, out)

            actions.append(act)
        elif kind == 5:
            name = rng.choice(names)
            lines += [f"{pad}for e{depth} in items:", f"{pad}    {name} += e{depth} % 1000"]

            def act(env, out, name=name):
                for e in env["items"]:
                    env[name] = checked(env[name] + (e - trunc_div(e, 1000) * 1000))

            actions.append(act)
        else:
            lines.append(f"{pad}text += str({rng.choice(names)}) + \",\"")
            name = lines[-1].split("str(")[1].split(")")[0]
            actions.append(lambda env, out, name=name: env.__setitem__(
                "text", env["text"] + str(env[name]) + ","))

    def run(env, out):
        for act in actions:
            act(env, out)

    return lines, run


def program(rng):
    names = ["a", "b", "c", "d"]
    start = {n: rng.randint(-1000, 1000) for n in names}
    lines, run = statements(rng, names, 1, 0)
    source = ["function main():", "    items: List<int> = List()", "    text = \"\""]
    source += [f"    {n} = {v}" for n, v in start.items()]
    source += lines + ["    print(a, b, c, d, len(items))", "    print(text)"]
    env = dict(start, items=[], text="")
    out = []
    try:
        run(env, out)
        out.append(" ".join(str(env[n]) for n in names) + f" {len(env['items'])}")
        out.append(env["text"])
        expected = (0, "".join(line + "\n" for line in out))
    except Overflow:
        expected = (101, None)  # the program must stop, saying why
    return "\n".join(source) + "\n", expected


def generate(rng):
    source, (code, output) = program(rng)
    return source, (code, output)


def rich(rng):
    source, output = fuzz_rich.program(rng)
    return source, (0, output)


def randomly(count, seed, folder, make=generate):
    backends = [("c", []), ("llvm", ["--backend", "llvm"])]
    if (root / "backend" / "cranelift" / "target" / "release" / ("dustinc-clif" + EXE)).exists():
        backends.append(("cranelift", ["--backend", "cranelift"]))
    bad = []
    stopped = [0]

    def one(number):
        rng = random.Random(seed * 1000003 + number)
        source, (code, output) = make(rng)
        work = folder / str(number)
        work.mkdir()
        (work / "p.dust").write_text(source, encoding="utf-8", newline="\n")
        stopped[0] += code == 101
        os_env = dict(os.environ, DUST_LEAK_CHECK="1")
        for name, options in backends:
            exe = work / (name + EXE)
            built = subprocess.run([dustinc, "build", "p.dust", "-o", str(exe), *options],
                                   cwd=work, capture_output=True, encoding="utf-8", timeout=300)
            if built.returncode != 0:
                bad.append((number, f"{name}: does not build\n{built.stderr[:400]}", source))
                break
            r = subprocess.run([str(exe)], capture_output=True, encoding="utf-8", timeout=60,
                               env=os_env)
            if r.returncode != code or (code == 0 and r.stdout != output):
                bad.append((number, f"{name}: exit {r.returncode}, wanted {code}\n"
                                    f"{r.stderr[:200]}", source))
                break
            if code == 101 and "integer overflow" not in r.stderr:
                bad.append((number, f"{name}: stopped for another reason: {r.stderr[:200]}", source))
                break
        shutil.rmtree(work, ignore_errors=True)

    with concurrent.futures.ThreadPoolExecutor(6) as pool:
        list(pool.map(one, range(count)))
    print(f"backends: {', '.join(n for n, _ in backends)}; "
          f"{stopped[0]} of the programs overflow on purpose")
    return bad


def main():
    if len(sys.argv) < 2 or sys.argv[1] not in ("broken", "accepted", "random", "rich"):
        sys.exit(__doc__)
    mode = sys.argv[1]
    count = int(sys.argv[2]) if len(sys.argv) > 2 else 500
    seed = int(sys.argv[3]) if len(sys.argv) > 3 else random.randrange(1, 100000)
    with tempfile.TemporaryDirectory() as temporary:
        modes = {"broken": broken, "accepted": accepted, "random": randomly,
                 "rich": lambda *a: randomly(*a, make=rich)}
        bad = modes[mode](count, seed, pathlib.Path(temporary))
    keep.mkdir(parents=True, exist_ok=True)
    for number, why, source in bad:
        (keep / f"{mode}-{seed}-{number}.dust").write_text(source, encoding="utf-8", newline="\n")
    for number, why, source in bad[:8]:
        print(f"--- case {number}: {why}")
    print(f"{mode}: {count} programs, seed {seed}, {len(bad)} problems"
          + (f" (saved in {keep})" if bad else ""))
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
