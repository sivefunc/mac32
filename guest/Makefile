# 32-bit guest libraries, linked against a stub i386 libSystem.
# These dylibs are committed to the repo because Xcode 21's ld64 dropped
# i386 linking support. Rebuild on a system with i386 ld64 (e.g., CI) when
# guest/ source changes.
CC = clang
LLVM ?= $(HOME)/Developer/mac32-deps/llvm-project
export LLVM
CFLAGS = -target i386-apple-macos10.6 -O2 -fno-stack-protector -fno-builtin -Wall
LINK = $(CC) $(CFLAGS) -dynamiclib -nostdlib -Wl,-w

# Check if the toolchain can link i386. If not, skip rebuilding the dylibs
# (they're committed to the repo and should be used as-is).
CAN_LINK_I386 := $(shell echo 'int x;' | $(CC) -target i386-apple-macos10.6 -x c -dynamiclib -nostdlib -o /dev/null - 2>/dev/null && echo yes || echo no)

all: selftest.dylib libmac32rt.dylib libmac32cxx.dylib libmac32cxx2.dylib libmac32ios.dylib extest.dylib

ifeq ($(CAN_LINK_I386),no)
# Toolchain can't link i386. Verify the committed dylibs exist; if so, do nothing.
# If missing, error with a clear message.
GUEST_DYLIBS := selftest.dylib libmac32rt.dylib libmac32cxx.dylib libmac32cxx2.dylib libmac32ios.dylib extest.dylib
MISSING := $(wildcard $(foreach f,$(GUEST_DYLIBS),$(if $(wildcard $(f)),,$(f))))

selftest.dylib libmac32rt.dylib libmac32cxx.dylib libmac32cxx2.dylib libmac32ios.dylib extest.dylib:
ifeq ($(MISSING),)
	@echo "guest dylibs present (committed); skipping i386 link (toolchain lacks i386 support)"
else
	@echo "error: toolchain cannot link i386 and guest dylibs are missing: $(MISSING)" >&2
	@echo "hint: checkout from git or rebuild on a system with i386 ld64 support" >&2
	@false
endif

clean:
	@echo "guest dylibs are committed to the repo; not removing (toolchain lacks i386 support)"

else
# Toolchain can link i386. Build normally.

selftest.dylib: selftest.c libSystem.tbd
	$(LINK) $^ -o $@

libmac32rt.dylib: rt.c rtstring.c objcexc.c setjmp.s tlv.s libSystem.tbd
	$(LINK) -install_name /usr/lib/libmac32rt.dylib $^ -o $@

# LLVM libc++ for programs linked against /usr/lib/libc++.1.dylib
libmac32cxx2.dylib: cxxrt/build-libcxx.sh
	cxxrt/build-libcxx.sh
	$(CC)++ -target i386-apple-macos10.7 -dynamiclib -nostdlib -Wl,-w -Wl,-undefined,dynamic_lookup \
	  -Wl,-not_for_dyld_shared_cache -install_name /usr/lib/libmac32cxx2.dylib \
	  $$(cat cxxrt/obj/cxx/list) libSystem.tbd -o $@

# GCC 4-shaped iostreams (cin/cout, string and file streams); the string
# members and the rest of libc come from the other images at load time
libmac32ios.dylib: iostream.cpp libSystem.tbd
	$(CC)++ -target i386-apple-macos10.7 -O2 -std=c++17 -nostdinc++ -fno-stack-protector -fexceptions -frtti -Wall \
	  -dynamiclib -nostdlib -Wl,-w -Wl,-undefined,dynamic_lookup -Wl,-not_for_dyld_shared_cache -install_name /usr/lib/libmac32ios.dylib \
	  iostream.cpp libSystem.tbd -o $@

# LLVM libunwind + libc++abi for the guest (C++ exceptions, RTTI, dynamic_cast)
libmac32cxx.dylib: cxxrt/build.sh cxxrt/libSystem.tbd
	cxxrt/build.sh
	$(CC) -target i386-apple-macos10.7 -dynamiclib -nostdlib -Wl,-w -install_name /usr/lib/libmac32cxx.dylib \
	  cxxrt/obj/*.o cxxrt/libSystem.tbd -o $@

extest.dylib: extest.cpp libmac32cxx.dylib libSystem.tbd
	$(CC)++ -target i386-apple-macos10.7 -O1 -fno-stack-protector -fexceptions -frtti -nostdinc++ \
	  -I$(LLVM)/libcxxabi/include -dynamiclib -nostdlib -Wl,-w \
	  extest.cpp libmac32cxx.dylib cxxrt/libSystem.tbd -o $@

clean:
	rm -f *.dylib

endif  # CAN_LINK_I386
