BLOOD ?= $(HOME)/.blood/bin/blood
HOST_CFLAGS = -std=c11 -Wall -Wextra -Werror -O2 -I target -I runtime
HOST_SOURCES := $(sort $(wildcard runtime/*.c runtime/*.S))

.PHONY: all check test build cdylib c-test bench clean

all: check test cdylib c-test integration

check:
	$(BLOOD) check --all-errors

test:
	$(BLOOD) test --engine native

APP_TOOLS := target/app_build.py target/app_coverage.py target/test_bundle.py target/app_control.py target/app_session.py target/app_viewer.html target/studio.py target/studio.html target/ios_runtime_pack.py target/android_x86_probe.py target/android_vm_ctl.py target/android_container_ctl.py
$(APP_TOOLS) target/dyld_aot.py target/simulator_runtime.py target/runtime_image.py target/guest_app.py: target/%: tools/%
	mkdir -p target
	cp $< $@.new
	mv -f $@.new $@

target/bx-touchd: tools/bx_touchd.c
	mkdir -p target
	clang -std=c11 -Wall -Wextra -Werror -O2 -static $< -o $@.new
	strip $@.new || true
	mv -f $@.new $@

build: cdylib simfb target/bx-touchd $(APP_TOOLS) target/dyld_aot.py target/simulator_runtime.py target/runtime_image.py target/guest_app.py
	mkdir -p target
	$(BLOOD) build bloodx86sim.main --opt 3 -o target/bloodx86sim

cdylib: target/libblood_arm64jit.so target/arm64host target/guest_app.py target/dyld_aot.py

target/libblood_arm64jit.a target/blood_arm64jit.h &: $(wildcard pkg/a64_core/*.blood pkg/x64_jit/*.blood) workspace.blood
	mkdir -p target
	$(BLOOD) build x64_jit --emit staticlib --opt 3 --emit-header target/blood_arm64jit.h -o target/libblood_arm64jit.a

target/libblood_arm64jit.so: target/libblood_arm64jit.a target/blood_arm64jit.h $(HOST_SOURCES) $(wildcard runtime/*.h) runtime/symbols.map
	clang $(HOST_CFLAGS) -fPIC -shared $(HOST_SOURCES) -o $@.new \
		-Wl,--whole-archive target/libblood_arm64jit.a -Wl,--no-whole-archive \
		-Wl,-z,defs,--version-script=runtime/symbols.map -lm -pthread -ldl
	mv -f $@.new $@

target/arm64host: tools/arm64host.c tools/darling_exec.c tools/darling_exec.h runtime/arm64host.h runtime/sfbr.h
	mkdir -p target
	clang $(HOST_CFLAGS) $< tools/darling_exec.c -Wl,-rpath,'$$ORIGIN' -ldl -o $@

c-test: cdylib target/test_threads target/test_publication target/test_mops target/test_exclusive target/test_native_abi
	clang -O2 -I target tests/c_harness/test_darling_bridge.c -L target -lblood_arm64jit -Wl,-rpath,'$$ORIGIN' -o target/test_darling_bridge
	./target/test_darling_bridge
	./target/test_threads
	./target/test_publication
	./target/test_exclusive
	./target/test_mops
	./target/test_native_abi

target/test_native_abi: tests/c_harness/test_native_abi.c target/libblood_arm64jit.so
	clang $(HOST_CFLAGS) $< -L target -lblood_arm64jit -Wl,-z,now,-rpath,'$$ORIGIN' -o $@

target/test_threads target/test_publication target/test_mops target/test_exclusive: target/test_%: tests/c_harness/test_%.c target/libblood_arm64jit.so
	clang $(HOST_CFLAGS) -pthread $< -L target -lblood_arm64jit -Wl,-rpath,'$$ORIGIN' -o $@

bench: build
	./target/bloodx86sim bench

clean:
	rm -rf target

.PHONY: simfb integration
simfb: target/simfb

target/simfb: tools/simfb.c tools/png_writer.c tools/png_writer.h runtime/sfbr.h
	mkdir -p target
	clang $(HOST_CFLAGS) $< tools/png_writer.c -o $@ -lrt -ldl

integration: build simfb target/test_threads target/test_native_abi
	python3 tests/integration.py
	python3 tests/control.py
	python3 tests/standalone.py
	python3 tests/imports.py
	python3 tests/catalog.py
	python3 tests/runtime_import.py
	python3 tests/debugger.py
	python3 tests/profiler.py
	python3 tests/objc.py
	@if command -v ld64.lld >/dev/null; then $(MAKE) guest-test; else echo "skip guest-test (no ld64.lld)"; fi
	python3 tests/android_apk.py
	python3 tests/android_vm.py

.PHONY: backend-test
backend-test: build
	python3 tests/backend.py

.PHONY: differential
differential: target/differential
	python3 tests/isa.py
	python3 tests/isa.py --require-jit jit_vectors structures indexed shifts integer_ext boundaries jit_fp_bits jit_fp_compare cache_line mops
	python3 tests/isa.py --require-jit --fpcr 0x7c80000 --fpsr 0xf800009f jit_fp_bits
	python3 tests/isa.py --require-jit --oracle interp cssc
	@if grep -qw cx16 /proc/cpuinfo; then \
		python3 tests/isa.py --require-jit atomics rcpc && \
		python3 tests/isa.py --require-jit --oracle interp atomics rcpc rcpc3 lse128; \
	else python3 tests/isa.py --oracle interp rcpc3 lse128; fi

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

.PHONY: darling-stage darling-guest-test scope-guest-test
scope-guest-test: build
	python3 tests/scope_guest.py

darling-guest-test: build
	python3 tests/darling_guest.py

STAGE_PREFIX ?= $(CURDIR)/target/darling-blood
darling-stage: cdylib
	python3 tools/install_darling.py "$(STAGE_PREFIX)" --from-app

guest-shims:
	$(SOURCE_SYNC) darling
	$(MAKE) -C "$(X86SIM_SRC)" mac

retail:
	$(SOURCE_SYNC) idroid
	$(MAKE) -C "$(X86SIM_SRC)" retail

.PHONY: guest-compat guest-test guest-display-test
guest-compat:
	$(MAKE) -C guest
guest-test: cdylib
	$(MAKE) -C guest check
guest-display-test: build
	$(MAKE) -C guest display
	python3 tests/guest_display.py

.PHONY: codec-test
codec-test:
	X86SIM_SRC="$(abspath $(X86SIM_SRC))" python3 tests/codecs.py

.PHONY: guest-foundation-test
guest-foundation-test: cdylib guest-compat
	python3 tests/guest_foundation.py

.PHONY: app-sdk
app-sdk: build
	$(MAKE) -C guest xctest

.PHONY: ui-demo
ui-demo: build
	$(MAKE) -C guest demo

.PHONY: ui-test ui-display-test
ui-test: ui-demo
	python3 tests/guest_png.py
	$(MAKE) -C guest ../target/guest/ui.sim
	python3 tests/guest_ui.py
ui-display-test: ui-demo
	$(MAKE) -C guest ../target/guest/ui.sim
	BX_TEST_SIMFB="$(BX_APP)/host/simfb/arm64/SimFramebuffer.framework" python3 tests/guest_ui.py GuestUI.test_unmodified_framework

.PHONY: guest-xctest
guest-xctest: build
	$(MAKE) -C guest test-bundles
	python3 tests/guest_xctest.py

.PHONY: app-build-test
app-build-test: app-sdk
	python3 tests/app_build.py

.PHONY: studio-apps package package-test
studio-apps: build
	$(MAKE) -C guest test-bundles
	rm -rf target/Controls.app target/Form.app target/Notes.app
	./target/bloodx86sim app build -o target/Controls.app tests/guest/controls.m
	./target/bloodx86sim app build -o target/Form.app tests/guest/form.m
	./target/bloodx86sim app build -o target/Notes.app tests/guest/navigation.m
	python3 tools/build_demo_apks.py

package: studio-apps
	python3 tools/package.py

package-test: package
	python3 tests/package.py

.PHONY: darling-codec-test
darling-codec-test: cdylib
	X86SIM_SRC="$(abspath $(X86SIM_SRC))" python3 tests/darling_codecs.py

# Instrument the host C implementation. Blood and translated code have
# different ABIs from Clang's function type metadata.
SAN := target/asan
SAN_FLAGS := $(HOST_CFLAGS) -g -O1 -fno-omit-frame-pointer \
	-fsanitize=address,undefined -fno-sanitize=function
$(SAN)/libblood_arm64jit.so: target/libblood_arm64jit.a target/blood_arm64jit.h $(HOST_SOURCES) $(wildcard runtime/*.h) runtime/symbols.map
	mkdir -p $(SAN)
	clang $(SAN_FLAGS) -fPIC -shared $(HOST_SOURCES) -o $@ \
		-Wl,--whole-archive target/libblood_arm64jit.a -Wl,--no-whole-archive \
		-Wl,--version-script=runtime/symbols.map -lm -ldl -pthread

$(SAN)/arm64host: $(SAN)/libblood_arm64jit.so tools/arm64host.c tools/darling_exec.c tests/c_harness/font_cleanup.c tools/darling_exec.h
	clang $(SAN_FLAGS) $(filter %.c,$^) -Wl,-rpath,'$$ORIGIN' -ldl -o $@

$(SAN)/test_%: tests/c_harness/test_%.c $(SAN)/libblood_arm64jit.so
	clang $(SAN_FLAGS) $< -pthread -L $(SAN) -lblood_arm64jit -Wl,-rpath,'$$ORIGIN' -o $@

.PHONY: sanitizer-test
sanitizer-test: export ASAN_OPTIONS = detect_leaks=1:halt_on_error=1
sanitizer-test: export ASAN_SYMBOLIZER_PATH = $(shell command -v llvm-symbolizer)
sanitizer-test: export UBSAN_OPTIONS = halt_on_error=1:print_stacktrace=1
sanitizer-test: build $(SAN)/arm64host $(SAN)/test_exclusive $(SAN)/test_mops $(SAN)/test_threads $(SAN)/test_publication
	cp target/bloodx86sim target/simfb target/guest_app.py target/dyld_aot.py $(SAN)/
	$(SAN)/test_exclusive
	$(SAN)/test_mops
	$(SAN)/test_threads
	$(SAN)/test_publication
	BX_TEST_TOOLS=$(abspath $(SAN)) PYTHONPATH=tests python3 -m unittest standalone debugger

# Build targets share the same guest output tree. Run these groups in
# order even when invoked from a parallel parent make.
.PHONY: offline-test full-test
offline-test:
	$(MAKE) -j1 all differential codec-test ui-test guest-xctest app-build-test package-test

full-test: offline-test
	$(MAKE) -j1 source-check upstream-test backend-test darling-codec-test \
		guest-display-test guest-foundation-test ui-display-test scope-guest-test darling-guest-test
