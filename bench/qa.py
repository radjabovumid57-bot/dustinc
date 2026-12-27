"""The same mistake written in dustinc, Rust and Python: who notices, and when.

    python bench/qa.py

"build": the compiler refuses. "run": the program stops with an error.
"silent": it finishes as if nothing happened (its output is shown).
"""
import pathlib
import subprocess
import sys

here = pathlib.Path(__file__).resolve().parent
root = here.parent
out = root / "build" / "qa"
dustinc = str(root / "build" / "Release" / "dustinc.exe")
rustc = str(pathlib.Path.home() / ".cargo" / "bin" / "rustc.exe")

CASES = {}

CASES["number plus text"] = ('''
function main():
    count = 5
    print(count + "!")
''', '''
fn main() { let count = 5; println!("{}", count + "!"); }
''', '''
count = 5
print(count + "!")
''')

CASES["typo in a rare branch"] = ('''
function main():
    total = 10
    if total > 1000:
        print(totl)
    print(total)
''', '''
fn main() { let total = 10; if total > 1000 { println!("{}", totl); } println!("{}", total); }
''', '''
total = 10
if total > 1000:
    print(totl)
print(total)
''')

CASES["list changed while walking it"] = ('''
function main():
    items: List<int> = [1, 2, 3, 4]
    for x in items:
        if x > 0:
            items.pop()
    print(len(items))
''', '''
fn main() {
    let mut list = vec![1, 2, 3, 4];
    for x in &list { if *x > 0 { list.pop(); } }
    println!("{}", list.len());
}
''', '''
items = [1, 2, 3, 4]
for x in items:
    if x > 0:
        items.pop()
print(len(items), "- should be 0")
''')

CASES["index past the end"] = ('''
function main():
    items = [1, 2, 3]
    i = 3
    print(items[i])
''', '''
fn main() { let items = vec![1, 2, 3]; let i = std::hint::black_box(3); println!("{}", items[i]); }
''', '''
items = [1, 2, 3]
i = 3
print(items[i])
''')

CASES["division by zero"] = ('''
function main():
    zero = 0
    print(10 / zero)
''', '''
fn main() { let zero = std::hint::black_box(0); println!("{}", 10 / zero); }
''', '''
zero = 0
print(10 // zero)
''')

CASES["integer overflow"] = ('''
function main():
    money = 9223372036854775807
    money += 1
    print(money)
''', '''
fn main() { let mut money: i64 = std::hint::black_box(i64::MAX); money += 1; println!("{}", money); }
''', '''
money = 9223372036854775807
money += 1
print(money, "- correct: Python numbers have no limit")
''')

CASES["two threads, one counter"] = ('''
counter = 0

function add():
    for i in 0..100000:
        counter += 1

function main():
    a = spawn add()
    b = spawn add()
    a.join()
    b.join()
    print(counter)
''', '''
fn main() {
    let mut counter = 0;
    let a = std::thread::spawn(|| for _ in 0..100000 { counter += 1; });
    let b = std::thread::spawn(|| for _ in 0..100000 { counter += 1; });
    a.join().unwrap();
    b.join().unwrap();
    println!("{}", counter);
}
''', '''
import sys, threading, time
counter = 0
def add():
    global counter
    for i in range(2000):
        value = counter
        time.sleep(0)          # another thread runs here
        counter = value + 1
a = threading.Thread(target=add)
b = threading.Thread(target=add)
a.start(); b.start(); a.join(); b.join()
print(counter, "- should be 4000")
''')

CASES["a variant forgotten in match"] = ('''
enum State:
    Open
    Closed
    Broken

function main():
    s = State.Open
    match s:
        case Open:
            print("open")
        case Closed:
            print("closed")
''', '''
#[allow(dead_code)]
enum State { Open, Closed, Broken }
fn main() {
    match State::Open { State::Open => println!("open"), State::Closed => println!("closed") }
}
''', '''
from enum import Enum
State = Enum("State", "OPEN CLOSED BROKEN")
match State.OPEN:
    case State.OPEN:
        print("open")
    case State.CLOSED:
        print("closed")
''')

CASES["list used after handing it over"] = ('''
function main():
    a: List<int> = List()
    a.push(1)
    b = a
    b.push(2)
    print(len(a))
''', '''
fn main() { let a = vec![1]; let mut b = a; b.push(2); println!("{}", a.len()); }
''', '''
a = [1]
b = a
b.append(2)
print(len(a), "- a changed too")
''')


def run(command):
    r = subprocess.run(command, capture_output=True, encoding="utf-8", errors="replace",
                       timeout=120, cwd=out)
    return r.returncode, r.stdout.strip(), r.stderr.strip()


def first_error(text):
    for line in text.splitlines():
        if "error" in line.lower() or "panic" in line.lower() or "Error:" in line:
            return line.split("out\\qa\\")[-1][:110]
    return text.splitlines()[-1][:110] if text else ""


def main():
    out.mkdir(parents=True, exist_ok=True)
    sys.stdout.reconfigure(encoding="utf-8")
    score = {name: {"build": 0, "run": 0, "silent": 0} for name in ("dust", "rust", "python")}
    for number, (title, (dust, rust, py)) in enumerate(CASES.items()):
        print(f"\n== {title}")
        for name, code, suffix in (("dust", dust, "dust"), ("rust", rust, "rs"),
                                   ("python", py, "py")):
            source = out / f"case{number}.{suffix}"
            source.write_text(code.lstrip("\n"), encoding="utf-8")
            exe = out / f"case{number}-{name}.exe"
            if name == "python":
                status, output, errors = run([getattr(sys, "_base_executable", sys.executable),
                                              source.name])
                built = True
            else:
                command = ([dustinc, "build", source.name, "-o", str(exe)]
                           if name == "dust" else [rustc, "-C", "opt-level=3", source.name,
                                                   "-o", str(exe)])
                status, output, errors = run(command)
                built = status == 0
                if built:
                    status, output, errors = run([str(exe)])
            verdict = "build" if not built else "run" if status != 0 else "silent"
            score[name][verdict] += 1
            print(f"  {name:8}{verdict:8}{output if verdict == 'silent' else first_error(errors)}")
    print("\n            build  run  silent")
    for name, counts in score.items():
        print(f"  {name:8}{counts['build']:7}{counts['run']:5}{counts['silent']:8}")


main()
