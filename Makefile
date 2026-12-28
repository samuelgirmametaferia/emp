CC ?= clang
CFLAGS ?= -O2 -g -Wall -Wextra
SRC = src/base.c src/lex.c src/parse.c src/type.c src/ledger.c src/ir.c src/lower.c src/llvm.c src/wasm.c

all: build/emp

# The library and the runtime are built into the compiler, so it is a single file.
build/embed.c: std/std.em rt/rt.c tools/embed.sh
	@mkdir -p build
	@tools/embed.sh > $@

build/emp: $(SRC) src/main.c build/embed.c src/emp.h src/lower.h
	$(CC) -std=gnu11 $(CFLAGS) -Wno-gnu-statement-expression -o $@ $(SRC) src/main.c build/embed.c

test: build/emp
	@tests/run.sh
	@tests/chaos/run.sh

clean:
	rm -rf build
# The browser version: the compiler and the runtime as two WebAssembly modules.
WASM_CC ?= $(firstword $(wildcard /opt/homebrew/opt/llvm/bin/clang /opt/homebrew/opt/llvm@22/bin/clang) clang)
WASM = $(WASM_CC) --target=wasm32 -std=gnu11 -O2 -nostdlib -mbulk-memory -msign-ext -mnontrapping-fptoint -Iweb/include -Wno-gnu-statement-expression -fno-builtin
wasm: web/empc.wasm web/rt.wasm
web/empc.wasm: $(SRC) src/web.c build/embed.c src/emp.h src/lower.h
	$(WASM) -Wl,--no-entry,--strip-all,-z,stack-size=8388608 -o $@ $(SRC) src/web.c build/embed.c
web/rt.wasm: rt/rt.c
	$(WASM) -Wl,--no-entry,--strip-all,--export-memory -o $@ rt/rt.c

.PHONY: all test clean wasm
