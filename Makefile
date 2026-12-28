CC      ?= gcc
CSTD    := -std=c17 -D_GNU_SOURCE -Iinclude -Isrc -pthread
WARN    := -Wall -Wextra -Wshadow -Wstrict-prototypes -Wpointer-arith -Werror
OPT     := -O2 -g
CFLAGS  := $(CSTD) $(WARN) $(OPT)
SRC     := $(wildcard src/*.c)
HDR     := $(wildcard src/*.h include/*.h)
HOOKS   := -DCP_HOOKS torture/sched.c
PY      ?= python3
N       ?= 10000
JOBS    := $(or $(CP_JOBS),4)
SEED    := $(or $(SEED),$(CP_SEED))
SEEDARG := $(if $(SEED),--seed $(SEED))
MUTANTS := $(shell awk '/^[0-9]/{print $$1}' torture/mutants.txt)

.PHONY: all setup verify format lint both-compilers test sanitize quick-torture demo torture \
        vm-torture mutants replay replay-check bench fuzz valgrind release-check clean clean-data gate-m0

all: build/libcrashproof.a build/cpdb

setup:
	scripts/setup.sh

# ---- the library and tool, with no test hooks inside ----
build/obj/%.o: src/%.c $(HDR)
	@mkdir -p build/obj
	$(CC) $(CFLAGS) -c $< -o $@

build/libcrashproof.a: $(patsubst src/%.c,build/obj/%.o,$(SRC))
	ar rcs $@ $^

build/cpdb: tools/cpdb.c build/libcrashproof.a
	$(CC) $(CFLAGS) $^ -o $@

build/ycsb: bench/ycsb.c build/libcrashproof.a
	$(CC) $(CFLAGS) $^ -lm -o $@

# ---- builds with crash points and the log of name changes ----
build/worker: torture/worker.c torture/sched.c $(SRC) $(HDR)
	@mkdir -p build
	$(CC) $(CFLAGS) $(HOOKS) torture/worker.c $(SRC) -o $@

build/worker-static: torture/worker.c torture/sched.c $(SRC) $(HDR)
	@mkdir -p build
	$(CC) $(CFLAGS) -static torture/worker.c $(SRC) -o $@

$(foreach m,$(MUTANTS),build/mutant-$(m)): build/mutant-%: torture/worker.c torture/sched.c $(SRC) $(HDR)
	@mkdir -p build
	$(CC) $(CFLAGS) -Wno-unused $(HOOKS) -DCP_MUTANT=$* torture/worker.c $(SRC) -o $@

build/toy-%: torture/toylog.c torture/worker.c src/io.c torture/sched.c $(HDR)
	@mkdir -p build
	$(CC) $(CFLAGS) $(HOOKS) -DTOYLOG -DCP_MUTANT=$* torture/toylog.c torture/worker.c src/io.c -o $@

# ---- checks ----
format:
	clang-format --dry-run -Werror $(SRC) $(HDR) tools/*.c torture/*.c tests/*.c fuzz/*.c bench/*.c

lint:
	$(PY) -m ruff check -q torture scripts tests
	clang --analyze --analyzer-output text -Xclang -analyzer-werror $(CSTD) $(SRC)

both-compilers:
	@mkdir -p build
	gcc $(CSTD) $(WARN) $(OPT) $(SRC) tools/cpdb.c -o build/cpdb-gcc
	clang $(CSTD) $(WARN) $(OPT) $(SRC) tools/cpdb.c -o build/cpdb-clang

build/unit: tests/unit.c torture/sched.c $(SRC) $(HDR)
	@mkdir -p build
	$(CC) $(CFLAGS) $(HOOKS) tests/unit.c $(SRC) -o $@

build/unit-asan: tests/unit.c torture/sched.c $(SRC) $(HDR)
	@mkdir -p build
	clang $(CSTD) $(WARN) -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all $(HOOKS) \
	  tests/unit.c $(SRC) -o $@

build/unit-tsan: tests/unit.c torture/sched.c $(SRC) $(HDR)
	@mkdir -p build
	clang $(CSTD) $(WARN) -O1 -g -fsanitize=thread $(HOOKS) tests/unit.c $(SRC) -o $@

test: build/unit
	build/unit
	$(PY) -m unittest discover -q -s tests -p 'test_*.py'

sanitize: build/unit-asan build/unit-tsan
	build/unit-asan
	setarch -R build/unit-tsan threads

valgrind: build/unit
	valgrind -q --error-exitcode=99 --leak-check=full --show-leak-kinds=definite,indirect \
	  --errors-for-leak-kinds=definite,indirect build/unit quick

quick-torture: build/worker
	$(PY) torture/driver.py run --bin build/worker --cycles 200 --jobs $(JOBS) --name quick --fresh $(SEEDARG)
	$(PY) torture/mutants.py --only 1,6

verify: format lint both-compilers all test sanitize quick-torture
	@echo "verify: all checks passed"

# ---- the proofs ----
gate-m0: $(foreach m,0 1 2 3 7,build/toy-$(m))
	$(PY) scripts/gate_m0.py

torture: build/worker
	$(PY) torture/driver.py run --bin build/worker --cycles $(N) --jobs $(JOBS) --name torture-$(N) \
	  $(SEEDARG) --out docs/results/torture.json

# Which removed syncs does a real kernel with ext4 notice? See docs/durability.md.
build/vm-mutant-%: torture/worker.c torture/sched.c $(SRC) $(HDR)
	$(CC) $(CFLAGS) -Wno-unused -static -DCP_MUTANT=$* torture/worker.c $(SRC) -o $@

vm-mutant-%: build/worker build/vm-mutant-%
	torture/vm/build_image.sh build/vm-mutant-$* initrd-$*.gz
	-$(PY) torture/vm/kill_loop.py --cycles $(or $(VMN),40) --jobs $(JOBS) --initrd data/vm/initrd-$*.gz \
	  --name vm-mutant-$* --fresh --out docs/results/vm-mutant-$*.json

mutants:
	$(PY) torture/mutants.py --out docs/results/mutants.json

vm-torture: build/worker build/worker-static
	torture/vm/build_image.sh
	$(PY) torture/vm/kill_loop.py --cycles $(N) --jobs $(JOBS) $(SEEDARG) --out docs/results/vm.json

replay-check: build/worker build/mutant-1
	$(PY) torture/driver.py twice --bin build/worker --cycles 100 --jobs $(JOBS)
	$(PY) torture/driver.py twice --bin build/mutant-1 --cycles 100 --jobs $(JOBS) --out docs/results/replay.json

replay: build/worker
	@test -n "$(SEED)" || { echo "usage: make replay SEED=<number>"; exit 2; }
	$(PY) torture/driver.py replay --bin $(or $(BIN),build/worker) --seed $(SEED)

demo: build/worker build/cpdb
	$(PY) scripts/demo.py

bench: build/ycsb
	$(PY) scripts/bench.py

fuzz:
	scripts/fuzz.sh $(or $(SECONDS_EACH),1200)

release-check:
	scripts/release_check.sh

clean:
	rm -rf build

clean-data:
	scripts/clean_data.sh
