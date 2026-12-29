BLOOD ?= $(HOME)/.blood/bin/blood

.PHONY: all check test build cdylib c-test bench clean

all: check test build cdylib c-test

check:
	$(BLOOD) check --all-errors

test:
	$(BLOOD) test --engine native

build:
	mkdir -p target
	$(BLOOD) build bloodx86sim.main --opt 3 -o target/bloodx86sim

cdylib:
	mkdir -p target
	$(BLOOD) build x64_jit --emit cdylib --emit-header target/blood_arm64jit.h -o target/libblood_arm64jit.so

c-test: cdylib
	clang -O2 -I target tests/c_harness/test_darling_bridge.c -L target -lblood_arm64jit -Wl,-rpath,'$$ORIGIN' -o target/test_darling_bridge
	./target/test_darling_bridge

bench: build
	./target/bloodx86sim bench

clean:
	rm -rf target
