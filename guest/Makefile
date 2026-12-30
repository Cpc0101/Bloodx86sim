# SDK-free ARM64 Simulator libraries and their integration tests.
OUT := ../target/guest
TARGET := -target arm64-apple-ios17.0-simulator
CFLAGS := $(TARGET) -ffreestanding -fno-stack-protector -fblocks -funwind-tables \
          -fno-omit-frame-pointer -std=c11 -Wall -Wextra -Werror -Oz -I. -MMD -MP
OBJCFLAGS := -fno-objc-arc -fno-objc-exceptions -fno-exceptions
LINK := ld64.lld -arch arm64 -platform_version ios-simulator 17.0 17.0 -fixup_chains -F$(OUT)
LIB := $(LINK) -dylib -install_name
SYSTEM := /System/Library/Frameworks
BLOCKS := $(OUT)/libsystem_blocks.dylib
XPC := $(OUT)/libxpc.dylib
UNWIND := $(OUT)/libunwind.dylib
OBJC := $(OUT)/libobjc.A.dylib
CF := $(OUT)/CoreFoundation
FOUNDATION := $(OUT)/Foundation
SURFACE := $(OUT)/IOSurface
CG := $(OUT)/CoreGraphics
HOST := ../target/arm64host
LIBPATH := --library-path "$(abspath $(OUT))"
PRELOAD := --load-dylib @executable_path/libsystem_blocks.dylib

.PHONY: all frameworks display check
all: $(BLOCKS) $(XPC) $(UNWIND) $(OBJC) frameworks

$(OUT):
	mkdir -p $@
$(OUT)/%.o: %.c Makefile | $(OUT)
	clang $(CFLAGS) -c $< -o $@
$(OUT)/%.o: %.s Makefile | $(OUT)
	clang $(TARGET) -c $< -o $@
$(OUT)/%.o: %.m Makefile | $(OUT)
	clang $(CFLAGS) $(OBJCFLAGS) -c $< -o $@
$(OUT)/test-%.o: ../tests/guest/%.c Makefile | $(OUT)
	clang $(CFLAGS) -c $< -o $@
$(OUT)/test-%.o: ../tests/guest/%.m Makefile | $(OUT)
	clang $(CFLAGS) $(OBJCFLAGS) -c $< -o $@
$(OUT)/test-arc.o: private OBJCFLAGS := -fobjc-arc -fobjc-exceptions -fexceptions
$(OUT)/root.o $(OUT)/test-unwind.o $(OUT)/test-foundation.o: private OBJCFLAGS := -fno-objc-arc -fobjc-exceptions -fexceptions
-include $(wildcard $(OUT)/*.d)

$(BLOCKS): $(OUT)/blocks.o libSystem.tbd
	$(LIB) /usr/lib/system/$(@F) -o $@ $^
$(XPC): $(OUT)/xpc.o $(BLOCKS) libSystem.tbd
	$(LIB) /usr/lib/system/$(@F) -o $@ $^
$(UNWIND): $(OUT)/unwind.o $(OUT)/raise.o libSystem.tbd
	$(LIB) /usr/lib/system/$(@F) -o $@ $^
$(OBJC): $(addprefix $(OUT)/,objc.o autorelease.o reflection.o properties.o monitor.o exception.o message.o root.o) \
         $(UNWIND) $(BLOCKS) libSystem.tbd
	$(LIB) /usr/lib/$(@F) -o $@ $^
$(CF): $(addprefix $(OUT)/,core.o numbers.o strings.o bplist.o plist.o collections.o arrays.o defaults.o literals.o objects.o kvc.o) $(OBJC) libSystem.tbd
	$(LIB) $(SYSTEM)/$(@F).framework/$(@F) -o $@ $^
$(OUT)/timers.o: private OBJCFLAGS := -fobjc-arc -fobjc-exceptions -fexceptions
$(FOUNDATION): $(addprefix $(OUT)/,timers.o foundation.o bundle.o nsthread.o uuid.o json.o archive.o) $(OBJC) $(CF) $(BLOCKS) $(UNWIND) libSystem.tbd
	$(LIB) $(SYSTEM)/$(@F).framework/$(@F) -o $@ $(filter-out $(CF),$^) -reexport_library $(CF)
$(SURFACE): $(OUT)/surface.o $(CF) libSystem.tbd
	$(LIB) $(SYSTEM)/$(@F).framework/$(@F) -o $@ $^
$(CG): $(OUT)/geometry.o $(OUT)/drawing.o libSystem.tbd
	$(LIB) $(SYSTEM)/$(@F).framework/$(@F) -o $@ $^

# Let ld64.lld resolve Foundation's re-exports via -F for external clients.
frameworks: $(FOUNDATION) $(CF) $(CG) $(SURFACE)
	@for library in $(notdir $^); do \
	  mkdir -p "$(OUT)/$$library.framework" && \
	  ln -sfn "../$$library" "$(OUT)/$$library.framework/$$library" || exit 1; \
	done

SFB_DIR ?= $(BX_APP)/host/simfb/arm64/SimFramebuffer.framework
display: all $(OUT)/test-display.o
	ld64.lld -arch arm64 -platform_version ios-simulator 27.0 27.0 -fixup_chains -o $(OUT)/display.sim \
	    $(OUT)/test-display.o "$(SFB_DIR)/SimFramebuffer" $(SURFACE) $(CF) libSystem.tbd

PLAIN := compression codec_stream heap streams
WITH_BLOCKS := blocks sources main_queue
WITH_LIBS := drawing surface objc static plist unwind arc foundation xpc_echo
TESTS := $(PLAIN) $(WITH_BLOCKS) $(WITH_LIBS) binary serialization
$(addprefix $(OUT)/,$(addsuffix .sim,$(TESTS))): $(OUT)/%.sim: $(OUT)/test-%.o libSystem.tbd
	$(LINK) -o $@ $(filter-out libSystem.tbd,$^) libSystem.tbd
$(OUT)/compression.sim $(OUT)/codec_stream.sim: libcompression.tbd
$(OUT)/drawing.sim: $(CG)
$(OUT)/surface.sim: $(SURFACE) $(CF)
$(OUT)/objc.sim: $(OBJC) $(CF)
$(OUT)/static.sim: $(OBJC)
$(OUT)/xpc_echo.sim: $(XPC) $(BLOCKS)
$(OUT)/plist.sim $(OUT)/binary.sim: $(CF)
$(OUT)/arc.sim: $(CF) $(FOUNDATION) $(OBJC) $(BLOCKS) $(UNWIND) | frameworks
$(OUT)/foundation.sim $(OUT)/serialization.sim: $(CF) $(FOUNDATION) $(OBJC) $(UNWIND) | frameworks
$(OUT)/unwind.sim: $(CF) $(FOUNDATION) $(OBJC) $(UNWIND) | frameworks
check: all $(addprefix $(OUT)/,$(addsuffix .sim,$(TESTS)))
	@set -e; for name in $(PLAIN); do $(HOST) $(OUT)/$$name.sim; done
	@set -e; for name in $(WITH_BLOCKS); do $(HOST) $(PRELOAD) $(OUT)/$$name.sim; done
	@set -e; for name in $(WITH_LIBS); do $(HOST) $(LIBPATH) $(OUT)/$$name.sim; done
	python3 ../tests/guest_plist.py
	python3 ../tests/guest_serialization.py

# Optional UI subset and example, no Apple SDK or upstream checkout required.
UI := $(OUT)/UIKit
FONTS ?= /usr/share/fonts/truetype/dejavu
$(OUT)/glyphs.h: ../tools/font_metrics.py $(FONTS)/DejaVuSans.ttf $(FONTS)/DejaVuSans-Bold.ttf | $(OUT)
	python3 $< "$(FONTS)" $@
$(OUT)/text.o: $(OUT)/glyphs.h
$(OUT)/text.o: private CFLAGS += -I$(OUT)
$(OUT)/image.o $(OUT)/path.o $(OUT)/text.o $(OUT)/field.o $(OUT)/view.o $(OUT)/controller.o $(OUT)/navigation.o $(OUT)/application.o $(OUT)/controls.o: private OBJCFLAGS := -fobjc-arc -fobjc-exceptions -fexceptions
$(UI): $(addprefix $(OUT)/,view.o controller.o navigation.o controls.o text.o field.o image.o png.o path.o application.o display.o) \
       $(CG) $(SURFACE) $(FOUNDATION) $(CF) $(OBJC) $(BLOCKS) $(UNWIND) libSystem.tbd | frameworks
	$(LIB) $(SYSTEM)/UIKit.framework/UIKit -o $@ $^
.PHONY: ui
ui: all $(UI)
	mkdir -p $(OUT)/UIKit.framework
	ln -sfn ../UIKit $(OUT)/UIKit.framework/UIKit
$(OUT)/test-ui.o: private OBJCFLAGS := -fobjc-arc -fobjc-exceptions -fexceptions
UI_LIBS := $(UI) $(FOUNDATION) $(CF) $(CG) $(OBJC) $(UNWIND) $(BLOCKS) libSystem.tbd
$(OUT)/ui.sim: $(OUT)/test-ui.o $(UI_LIBS) | ui
	$(LINK) -o $@ $^
TIDE := ../target/Tide.app
$(OUT)/tide-%.o: ../examples/Tide/%.m Makefile | $(OUT)
	clang $(CFLAGS) -fobjc-arc -fobjc-exceptions -fexceptions -c $< -o $@
$(TIDE):
	mkdir -p $@
$(TIDE)/Info.plist: ../examples/Tide/Info.plist | $(TIDE)
	cp $< $@
$(TIDE)/Tide: $(OUT)/tide-main.o $(OUT)/tide-Coast.o $(UI_LIBS) | $(TIDE) ui
	$(LINK) -o $@ $^
.PHONY: demo
demo: $(TIDE)/Tide $(TIDE)/Info.plist

XCTEST := $(OUT)/XCTest
$(OUT)/expectation.o $(OUT)/ui_test.o $(OUT)/xctest.o: private OBJCFLAGS := -fobjc-arc -fobjc-exceptions -fexceptions
$(XCTEST): $(addprefix $(OUT)/,xctest.o expectation.o ui_test.o) $(UI_LIBS) | ui
	$(LIB) /Developer/Library/Frameworks/XCTest.framework/XCTest -o $@ $^
$(OUT)/xctest.sim: $(OUT)/xctest_main.o $(XCTEST) $(UI_LIBS) | ui
	$(LINK) -o $@ $^
.PHONY: xctest
xctest: $(OUT)/xctest.sim
	mkdir -p $(OUT)/XCTest.framework
	ln -sfn ../XCTest $(OUT)/XCTest.framework/XCTest
$(OUT)/test-units.o: private OBJCFLAGS := -fobjc-arc -fobjc-exceptions -fexceptions
$(OUT)/Units.xctest/Units: $(OUT)/test-units.o $(XCTEST) $(UI_LIBS) | xctest
	mkdir -p $(@D)
	$(LINK) -bundle -o $@ $^
../target/TideTests.xctest/TideTests: $(OUT)/tide-TideTests.o $(XCTEST) $(UI_LIBS) | xctest
	mkdir -p $(@D)
	$(LINK) -bundle -o $@ $^
$(OUT)/Units.xctest/Info.plist ../target/TideTests.xctest/Info.plist:
	mkdir -p $(@D)
	python3 -c 'import plistlib,sys; n=sys.argv[1]; print(plistlib.dumps(dict(CFBundleExecutable=n, CFBundleIdentifier="org.bloodx86sim."+n, CFBundlePackageType="BNDL", CFBundleSupportedPlatforms=["iPhoneSimulator"])).decode(),end="")' "$(basename $(notdir $(@D)))" >$@
.PHONY: test-bundles
test-bundles: demo $(OUT)/Units.xctest/Units $(OUT)/Units.xctest/Info.plist \
                ../target/TideTests.xctest/TideTests ../target/TideTests.xctest/Info.plist
