# Kurz

[![Tests](https://github.com/kurz-lang/kurz/actions/workflows/test.yml/badge.svg)](https://github.com/kurz-lang/kurz/actions/workflows/test.yml)
[![VS Code extension](https://img.shields.io/github/v/tag/kurz-lang/vscode-kurz?label=VS%20Code)](https://marketplace.visualstudio.com/items?itemName=Mewton1.kurz-lang)

Kurz is a small, readable programming language that is a little shorter than Python and runs as fast native code.

```
model Item:
    name: text
    price: float
    count: int = 1
    total() = price * count

items := [Item("tea", 2.5, 4), Item("cake", 6)]
for item in items: print("{item.name}: {item.total():.2f}")
print("Sum: {items.sum(.total()):.2f}")
```

```
tea: 10.00
cake: 6.00
Sum: 16.00
```

**[Read the documentation](https://kurz-lang.github.io/kurz/)**

## Why Kurz

- **Easy to read:** plain words, few symbols, and types that are worked out for you.
- **Few tokens:** in the [newest test](https://github.com/kurz-lang/benchmarks/blob/main/README.md#ten-strange-tasks), nine new AI agents wrote ten programs that Kurz had not been prepared for. The Kurz ones were 12% shorter than the Python ones and 46% shorter than the Rust ones, though the Kurz agents wrote more in total to get there.
- **Fast:** programs become machine code through LLVM. In that test, Kurz 0.0.21 is 12 times as fast as Python and takes 1.2 times as long as Rust.
- **Small in memory:** the middle one of the ten needs 7 MB, against 16 to 20 MB in Python and 6 MB in Rust. Memory is freed for you.
- **Compared openly:** an [older test in eight languages](https://github.com/kurz-lang/benchmarks/blob/main/README.md#ten-programs-in-eight-languages) also has C, Go, Nim, JavaScript and Lua, and shows where Kurz was behind; without the guide, its programs were 8% longer than the Python ones.
- **Finds mistakes early:** wrong types, missing inputs and unknown names are found before the program runs.
- **Everything included:** menus, tables and charts in the terminal, JSON, database tables, dates and times, web servers with forms, cookies, uploads and files, safe passwords, timed jobs, requests and tests need no extra packages.

Kurz is at an early stage, so names and rules can still change.

## Start

The easiest way: install the [Kurz Language extension](https://marketplace.visualstudio.com/items?itemName=Mewton1.kurz-lang) in VS Code (search for "Kurz" in the Extensions view). It comes with the whole language, runs, builds and tests programs with a click, gives suggestions while you type and underlines mistakes.

In Neovim, the plugin [kurz.nvim](https://github.com/kurz-lang/kurz.nvim) does the same.

Without either:

The setup downloads LLVM, about 45 MB (60 MB on Linux), which is all that running programs and building program files needs (Kurz has its own linker for Windows, Linux and Macs with Apple chips). Only a build for another system, on an Intel Mac, or of a program with its own C files downloads Clang, about 100 MB, the first time. Nothing is installed outside the Kurz folder.

**Windows** (64-bit Intel or AMD):

```
git clone https://github.com/kurz-lang/kurz.git
cd kurz
.\setup.cmd
.\kurz run hello.kurz
```

**Linux** (64-bit Intel, AMD or Arm) and **Mac** (Apple chips):

```
git clone https://github.com/kurz-lang/kurz.git
cd kurz
./setup.sh
./kurz run hello.kurz
```

| Command | What it does |
|---|---|
| `kurz run game.kurz` | Runs the program right away |
| `kurz build game.kurz` | Creates a program file that runs without Kurz |
| `kurz test game.kurz` | Runs the tests in the file |
| `kurz format game.kurz` | Gives the file the usual layout |
| `kurz install money` | Gets a [package](https://kurz-lang.github.io/kurz/#packages), which a program uses with `use money` |

## Packages

Games, sound and pictures are packages: get one with `kurz install window`, then write `use window`. `kurz search music` finds the ones that fit a word.

| Package | What it does |
|---|---|
| [window](https://github.com/kurz-lang/kurz-window) | A window for games, drawings and emulators, with the keyboard and the mouse |
| [sound](https://github.com/kurz-lang/kurz-sound) | Music and sound files, tones, and sound that the program makes itself |
| [images](https://github.com/kurz-lang/kurz-images) | Opens, changes, draws and saves pictures |
| [statistics](https://github.com/kurz-lang/kurz-statistics) | Median, percentiles, correlation and trends |

[Build a small game](https://kurz-lang.github.io/kurz/game.html) uses the first one, step by step.

## Examples

The [examples](https://github.com/kurz-lang/examples) go from a guessing game to an online store: programs that fill the terminal, web apps with accounts and databases, and small everyday tools.

## Use it with AI

AI models have not learned Kurz yet. Give them [llms.txt](docs/llms.txt), the language in one short file of about 1,500 tokens; [llms-web.txt](docs/llms-web.txt) adds JSON, databases and the web, and [llms-full.txt](docs/llms-full.txt) has all of it. The documentation shows how to [connect AI tools](https://kurz-lang.github.io/kurz/#ai) to it.

We [tested](https://github.com/kurz-lang/benchmarks/blob/main/README.md#ten-programs-in-eight-languages) how well it goes without the guide: an AI that only had the compiler and its messages got 5 of 10 Kurz programs right the first time, against 9 or 10 in the other languages, and all of them after corrections.

## Where things are

| Repository | Contents |
|---|---|
| [kurz](https://github.com/kurz-lang/kurz) | This one: the compiler, the standard library, the tests and the documentation |
| **Libraries** | |
| [libraries](https://github.com/kurz-lang/libraries) | The list of libraries that `kurz install` knows, and how to add yours |
| [kurz-window](https://github.com/kurz-lang/kurz-window), [kurz-sound](https://github.com/kurz-lang/kurz-sound), [kurz-images](https://github.com/kurz-lang/kurz-images) | The packages for games, sound and pictures |
| [kurz-statistics](https://github.com/kurz-lang/kurz-statistics) | A library for statistics, and a template for your own |
| **Editors and tools** | |
| [vscode-kurz](https://github.com/kurz-lang/vscode-kurz) | The VS Code extension |
| [kurz.nvim](https://github.com/kurz-lang/kurz.nvim) | The Neovim plugin |
| [raycast-kurz](https://github.com/kurz-lang/raycast-kurz) | A search of the documentation from Raycast |
| **Programs** | |
| [examples](https://github.com/kurz-lang/examples) | Programs to read and try |
| [benchmarks](https://github.com/kurz-lang/benchmarks) | Comparisons of tokens, speed and memory with other languages |

In this repository:

| Path | Contents |
|---|---|
| `kurz.exe`, `bin/` | The compiler, ready to use on Windows, and on Linux and Mac |
| `compiler/` | Its source: the compiler is written in Kurz, with support code in C |
| `lib/` | The standard library, written in Kurz: used without a `use` line |
| `docs/` | The documentation website, and the guides for AI: `llms.txt`, `llms-web.txt` and `llms-full.txt` |
| `tests/` | Tests: `kurz run tests/run.kurz` and `bash tests/web.sh` |
| `package-list.txt` | Only for versions of Kurz from before the list moved to [libraries](https://github.com/kurz-lang/libraries) |
| `mcp.kurz` | Lets AI tools search the guides |

To change the compiler, see [Changing the compiler](https://kurz-lang.github.io/kurz/#changing).

## Licence

[MIT](LICENSE)
