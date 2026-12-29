BLOOD ?= $(HOME)/.blood/bin/blood
HOST_CFLAGS = -std=c11 -Wall -Wextra -Werror -O2 -I target -I runtime
HOST_SOURCES := $(sort $(wildcard runtime/*.c))

.PHONY: all check test build cdylib c-test bench clean

all: check test cdylib c-test integration

check:
	$(BLOOD) check --all-errors

test:
	$(BLOOD) test --engine native

target/dyld_aot.py: tools/dyld_aot.py
	mkdir -p target
	cp $< $@.new
	mv -f $@.new $@

build: cdylib simfb target/dyld_aot.py
	mkdir -p target
	$(BLOOD) build bloodx86sim.main --opt 3 -o target/bloodx86sim

cdylib: target/libblood_arm64jit.so target/arm64host

target/libblood_arm64jit.a target/blood_arm64jit.h &: $(wildcard pkg/a64_core/*.blood pkg/x64_jit/*.blood) workspace.blood
	mkdir -p target
	$(BLOOD) build x64_jit --emit staticlib --opt 3 --emit-header target/blood_arm64jit.h -o target/libblood_arm64jit.a

target/libblood_arm64jit.so: target/libblood_arm64jit.a target/blood_arm64jit.h $(HOST_SOURCES) $(wildcard runtime/*.h) runtime/symbols.map
	clang $(HOST_CFLAGS) -fPIC -shared $(HOST_SOURCES) -o $@.new \
		-Wl,--whole-archive target/libblood_arm64jit.a -Wl,--no-whole-archive \
		-Wl,-z,defs,--version-script=runtime/symbols.map -lm -pthread -ldl
	mv -f $@.new $@

target/arm64host: tools/arm64host.c runtime/arm64host.h
	mkdir -p target
	clang $(HOST_CFLAGS) $< -Wl,-rpath,'$$ORIGIN' -ldl -o $@

c-test: cdylib target/test_threads target/test_publication
	clang -O2 -I target tests/c_harness/test_darling_bridge.c -L target -lblood_arm64jit -Wl,-rpath,'$$ORIGIN' -o target/test_darling_bridge
	./target/test_darling_bridge
	./target/test_threads
	./target/test_publication

target/test_threads target/test_publication: target/test_%: tests/c_harness/test_%.c target/libblood_arm64jit.so
	clang $(HOST_CFLAGS) -pthread $< -L target -lblood_arm64jit -Wl,-rpath,'$$ORIGIN' -o $@

bench: build
	./target/bloodx86sim bench

clean:
	rm -rf target

.PHONY: simfb integration
simfb: target/simfb

target/simfb: tools/simfb.c
	mkdir -p target
	clang -std=c11 -O2 -Wall -Wextra -Werror $< -o $@ -lrt

integration: build simfb target/test_threads
	python3 tests/integration.py
	python3 tests/control.py
	python3 tests/standalone.py
	python3 tests/catalog.py
	python3 tests/debugger.py
	python3 tests/profiler.py
	python3 tests/objc.py

.PHONY: backend-test
backend-test: build
	python3 tests/backend.py

.PHONY: differential
differential: target/differential
	python3 tests/isa.py

target/differential: target/libblood_arm64jit.so tests/c_harness/differential.c
	clang $(HOST_CFLAGS) $(CPPFLAGS) tests/c_harness/differential.c -L target -lblood_arm64jit \
		$(LDFLAGS) -lunicorn -Wl,-rpath,'$$ORIGIN' -o $@

.PHONY: upstream-test upstream-bench
upstream-bench: cdylib
	python3 tests/upstream.py --bench

upstream-test: cdylib
	python3 tests/upstream.py

# Keep upstream's SHA-1 gitlinks in their own superproject. An existing
# checkout can be selected with X86SIM_SRC without modifying global Git config.
X86SIM_SRC ?= $(CURDIR)/external/x86sim
BX_JOBS ?= 4
SOURCE_SYNC = python3 tools/upstream_source.py --source "$(X86SIM_SRC)" --jobs $(BX_JOBS)
DARLING_BUILD ?= $(X86SIM_SRC)/external/darling/build
DARLING_MODE ?= RelWithDebInfo
DARLING_PREFIX ?= $(X86SIM_SRC)/darling-prefix
MTLVK ?= $(X86SIM_SRC)/linux/mtlvk/target/release/mtlvk

.PHONY: submodules sources source-check mtlvk gpu-test darling-configure darling darling-install
.PHONY: guest-shims retail components
sources:
	$(SOURCE_SYNC)

submodules:
	$(SOURCE_SYNC) --recursive

source-check:
	$(SOURCE_SYNC) --check

mtlvk:
	$(SOURCE_SYNC) metal2vulkan
	cd "$(X86SIM_SRC)/linux/mtlvk" && cargo build --release --locked --jobs $(BX_JOBS)

gpu-test:
	python3 tools/components.py --gpu "$(abspath $(MTLVK))" --source "$(X86SIM_SRC)" $(if $(filter cpu,$(GPU)),--cpu,)

components:
	python3 tools/components.py

darling-configure:
	$(SOURCE_SYNC) --recursive darling dynarmic
	python3 tools/darling_assets.py --source "$(X86SIM_SRC)" --build "$(DARLING_BUILD)" \
		--prefix "$(DARLING_PREFIX)" --mode "$(DARLING_MODE)" $(if $(DARLING_ASSETS),--app "$(DARLING_ASSETS)",)

darling: darling-configure
	cmake --build "$(DARLING_BUILD)" --parallel $(BX_JOBS)

# Install to an isolated, non-setuid prefix. Staging with DESTDIR avoids
# shutting down another user's running Darling containers during install.
darling-install: darling cdylib
	python3 tools/install_darling.py "$(DARLING_PREFIX)" --source "$(X86SIM_SRC)" --build "$(DARLING_BUILD)"

.PHONY: darling-stage
STAGE_PREFIX ?= $(CURDIR)/target/darling-blood
darling-stage: cdylib
	python3 tools/install_darling.py "$(STAGE_PREFIX)" --from-app

guest-shims:
	$(SOURCE_SYNC) darling
	$(MAKE) -C "$(X86SIM_SRC)" mac

retail:
	$(SOURCE_SYNC) idroid
	$(MAKE) -C "$(X86SIM_SRC)" retail
