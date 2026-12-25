# softshell — Fixed-Boundary-Cost Reactive UI Shell (ISO C11 + 0-Import WASM + ESM)
#
# Targets:
#   make all     Build native bin/softshell and freestanding 0-import wasm/softshell.wasm
#   make native  Build native C11 binary bin/softshell (-O3 -std=c11 -Wall -Wextra -Werror -ffp-contract=off)
#   make wasm    Build freestanding 0-import wasm/softshell.wasm (wasm32-simd128)
#   make test    Verify -O0 == -O3 == WASM bit-exact parity, 0 WASM imports, and test suites
#   make bench   Run fixed-boundary O(1) reconciliation benchmark across 10^2 -> 10^5 mounted nodes
#   make clean   Remove compiled binaries and temporary build objects

CC       ?= cc
WASM_CC  ?= /opt/homebrew/opt/llvm/bin/clang
NODE     ?= node
LEAN     ?= $(shell command -v lean 2>/dev/null || echo lean)

CFLAGS   := -O3 -std=c11 -Wall -Wextra -Werror -ffp-contract=off
C0FLAGS  := -O0 -std=c11 -Wall -Wextra -Werror -ffp-contract=off
WFLAGS   := --target=wasm32 -O3 -msimd128 -mbulk-memory -fno-builtin -nostdlib -ffp-contract=off -std=c11 -Wall -Wextra -Werror
WLINK    := -Wl,--no-entry -Wl,--export-dynamic -Wl,--export=__heap_base -Wl,-z,stack-size=1048576 -Wl,--gc-sections -Wl,--strip-debug

CORE_SRC := src/softshell_core.c
CORE_HDR := src/softshell_core.h

.PHONY: all native wasm lean test bench clean

all: native wasm

lean:
	@mkdir -p build/lean
	@for m in policy algebra reverse_uno jolt_spec cavity_core softshell_focus kinetic_school; do \
		LEAN_PATH="$(CURDIR)/build/lean" $(LEAN) -R proofs/lean -DwarningAsError=true -o build/lean/$$m.olean proofs/lean/$$m.lean || exit 1; \
	done
	@LEAN_PATH="$(CURDIR)/build/lean" COLONY_LEAN_BIN=$(LEAN) colony-strip-gate lean --verify-kernel proofs/lean

native: bin/softshell

bin/softshell: $(CORE_SRC) $(CORE_HDR)
	@mkdir -p bin
	$(CC) $(CFLAGS) -DSOFTSHELL_NATIVE_MAIN $(CORE_SRC) -o $@

wasm: wasm/softshell.wasm

wasm/softshell.wasm: $(CORE_SRC) $(CORE_HDR)
	@mkdir -p wasm
	$(WASM_CC) $(WFLAGS) $(WLINK) $(CORE_SRC) -o $@

build:
	@mkdir -p build

build/softshell_o0: $(CORE_SRC) $(CORE_HDR) | build
	$(CC) $(C0FLAGS) -DSOFTSHELL_NATIVE_MAIN $(CORE_SRC) -o $@

test: native wasm build/softshell_o0
	@echo "==> Checking -O0 == -O3 == wasm32-simd128 bit-exact parity & 0 WASM imports"
	@O0_OUT=$$(./build/softshell_o0 verify); \
	 O3_OUT=$$(./bin/softshell verify); \
	 WASM_OUT=$$($(NODE) bin/softshell.mjs verify --backend wasm); \
	 echo "  -O0  : $$O0_OUT"; \
	 echo "  -O3  : $$O3_OUT"; \
	 echo "  WASM : $$WASM_OUT"; \
	 $(NODE) -e 'const [a,b,c] = process.argv.slice(1).map(JSON.parse); if (a.status!=="PASS"||b.status!=="PASS"||c.status!=="PASS"||a.selftest_hash!==b.selftest_hash||b.selftest_hash!==c.selftest_hash||c.wasm_imports!==0) { console.error("PARITY FAILURE"); process.exit(1); } console.log("PARITY OK:", a.selftest_hash, "imports=0");' "$$O0_OUT" "$$O3_OUT" "$$WASM_OUT"
	@if [ -f tests/bench_fixed_boundary.c ]; then \
		echo "==> Running C11 fixed-boundary suite (-O0 and -O3)"; \
		$(CC) $(C0FLAGS) -Isrc tests/bench_fixed_boundary.c $(CORE_SRC) -o build/bench_fixed_boundary_o0; \
		$(CC) $(CFLAGS)  -Isrc tests/bench_fixed_boundary.c $(CORE_SRC) -o build/bench_fixed_boundary_o3; \
		./build/bench_fixed_boundary_o0 --parity; \
		./build/bench_fixed_boundary_o3; \
	fi
	@if [ -f tests/verify_softshell.mjs ]; then \
		echo "==> Running ESM verification suite"; \
		$(NODE) tests/verify_softshell.mjs; \
	fi
	@echo "==> Running runnable demo smoke check"
	@$(NODE) bin/softshell.mjs demo > /dev/null
	@echo "==> All softshell tests PASSED"

bench: native wasm
	@if [ -f tests/bench_fixed_boundary.c ]; then \
		mkdir -p build; \
		$(CC) $(CFLAGS) -Isrc tests/bench_fixed_boundary.c $(CORE_SRC) -o build/bench_fixed_boundary_o3; \
		./build/bench_fixed_boundary_o3; \
	else \
		./bin/softshell bench; \
	fi

clean:
	rm -rf build bin/softshell

.PHONY: laws
laws: laws/hilbert3_u128.c laws/hilbert3_u128.inc
	@set -eu; d=$$(mktemp -d); trap 'rm -rf "$$d"' EXIT; \
	 cc -std=c11 -Wall -Wextra -Werror -ffp-contract=off -O3 -Ilaws laws/hilbert3_u128.c -o "$$d/o3" -lm; \
	 cc -std=c11 -Wall -Wextra -Werror -ffp-contract=off -O0 -Ilaws laws/hilbert3_u128.c -o "$$d/o0" -lm; \
	 cc -std=c11 -Wall -Wextra -Werror -ffp-contract=off -O2 -DGLEAN_TRUE -Ilaws laws/hilbert3_u128.c -o "$$d/true" -lm; \
	 O3=$$("$$d/o3"); O0=$$("$$d/o0"); TR=$$("$$d/true" 2>"$$d/w.txt"); \
	 test "$$O3" = "$$O0" && test "$$O3" = "$$TR"; \
	 grep -Eq '^[0-9]+ numbers were asked for and 0 of them were wrong$$' "$$d/w.txt"; \
	 echo "$$O3"
