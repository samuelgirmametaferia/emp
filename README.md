# EMP

EMP is a compiled, statically typed systems language. Every value belongs to a scope, and the
compiler tracks the lifetime of every variable and reference. There is no garbage collector.

```rust
struct Resource { name: string }
bind Resource { $ { println!("end {self.name}"); } }        // runs when a Resource ends

fn main() {
    lt first = Resource { name: "first" };
    {
        lt inner = Resource { name: "inner" };
        lt !kept = Resource { name: "kept" };               // passed out to the outer scope
    }                                                       // inner ends here
    lt moved = #first;                                      // moves; first can no longer be used
    println!("{kept.name} {moved.name}");
}
```

## Build

Requires clang and make. LLVM is not linked in: the compiler writes LLVM IR as text and clang
turns it into a program.

```sh
make
build/emp run examples/tour.em
build/emp build examples/sieve.em -o sieve
```

| Command | Result |
|---|---|
| `emp run FILE` | compile and run |
| `emp build FILE -o OUT` | compile to a program |
| `emp check FILE` | report errors only |
| `emp test FILE` | run the file's tests |

Options: `-O0` to `-O3`, `--sanitize`, `--emit-llvm`, `--emit-wasm OUT`, `--lifetimes`.

## Language

| Syntax | Meaning |
|---|---|
| `lt a = 1;` `lt mut a = 1;` | variable; `mut` lets inner scopes change it |
| `!x;` | pass a value or variable out of the scope and continue |
| `!!x;` | pass it out and stop the scope |
| `%loop!!;` `%fn!!x;` `%name!!;` | choose which scope to leave |
| `lt b = a;` `lt b = #a;` | copy; move |
| `$a;` | end a variable early |
| `$ { ... }` | clean-up block, runs when the scope ends |
| `&a` `&mut a` | reference; exclusive reference |
| `?i32` `nen` | a type that may be empty; the empty value |

Also included: structs, enums, `match` with guards, generics, contracts, closures, iterators,
recursive types through `Heap<T>`, `Result` with `?!!`, lists, fixed arrays, maps and
formatted printing. More programs are in [examples](examples).

Example error:

```
error[E091]: 'nums' has been moved, so it can no longer be used
  --> main.em:9:16
    9 |     lt count = nums.len() as i32;
      |                ^^^^
note: 'nums' was moved here
```

## Chaos functions

`chaos fn` trades checks for speed. The compiler builds the function twice: once as written, and
once with no bounds checks and with float maths the optimiser may reorder. Programs call the fast one.

- A crash inside it is caught, and the checked version runs instead.
- The first 8 runs and then about 1 in 64 are compared with the checked version. After one wrong
  answer the function stays on the checked version.
- `--chaos-report` prints the runs, the comparisons and an upper bound on the rate of wrong answers.

This is not a safety guarantee. A wrong answer in a run that was not compared goes unnoticed, and so
does a bad read that happens not to crash. Chaos functions take plain values and shared references,
pass a number, bool or char, and cannot print or read input. In the browser and with `--sanitize`
they run checked.

Milliseconds, best of 15 runs on an Apple M4 (`bench/run.py`):

| | EMP | EMP chaos | C `-O3` | C `-O3 -ffast-math` | Rust `-O3` |
|---|---|---|---|---|---|
| dot product | 173 | 46 | 172 | 43 | 171 |
| 500×500 matrix product | 66 | 32 | 82 | 39 | 65 |

Nearly all of the gain is from reordering float maths. Dropping the checks alone gave 0 to 6% in
five test programs, because the optimiser already removes most of them.

## Status

Not implemented yet: threads, trait objects, arenas, compile-time functions, macros, unions,
globals and the package manifest.

## Source

| Path | Contents |
|---|---|
| `src/lex.c` `src/parse.c` | source text to syntax tree |
| `src/type.c` `src/lower.c` | types, generics, code generation |
| `src/ledger.c` | lifetimes and references |
| `src/llvm.c` `src/wasm.c` | output as LLVM IR and WebAssembly |
| `rt/` `std/` | runtime in C, standard library in EMP |
| `web/` | browser version |
| `legacy/` | the first EMP compiler and its library |

## Tests

```sh
make test           # every program natively and in WebAssembly, and every error
tests/fuzz.py 60    # random changes to the test programs for 60 seconds
```

Native test programs run with address and undefined-behaviour checks and a leak count.
These tests are not a formal proof of memory safety.

## Browser version

`make wasm` needs a clang with the WebAssembly target and `wasm-ld` (Homebrew: `llvm`, `lld`).
