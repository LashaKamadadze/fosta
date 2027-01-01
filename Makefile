# make            the program, in build/fosta
# make test       every test
# make T=json test-one
# B=dir           another build directory (parallel work)
# SAN=1           address and undefined-behaviour sanitizers
# make release    what is shipped: build/release/fosta, its debug information beside it
# make install    the release, to PREFIX=/usr/local, and DESTDIR for packages
B ?= build
CC = gcc
CFLAGS = -std=gnu23 -O2 -g -Wall -Wextra -Wshadow -Wno-missing-field-initializers -Isrc -MMD -MP
CFLAGS += -ffile-prefix-map=$(CURDIR)=. # the debug information does not say in whose folder it was built
LDFLAGS =
# It reads what strangers send. So memory begins as zeros, a check that fails ends the program, and nobody jumps to where nothing begins.
# In every build, so that the tests see what is shipped
ARCH := $(firstword $(subst -, ,$(shell $(CC) -dumpmachine)))
CFLAGS += -fPIE -fno-strict-aliasing -ftrivial-auto-var-init=zero -fstrict-flex-arrays=3 -fstack-protector-strong -fstack-clash-protection -fno-strict-overflow
# Also the gaps in a struct and the rest of a union. gcc 15 and later; clang does not know it
CFLAGS += $(shell $(CC) -fzero-init-padding-bits=all -E -x c /dev/null >/dev/null 2>&1 && echo -fzero-init-padding-bits=all)
CFLAGS += $(if $(filter x86_64,$(ARCH)),-fcf-protection=full) $(if $(filter aarch64,$(ARCH)),-mbranch-protection=standard)
CFLAGS += -fzero-call-used-regs=used # no function leaves in a register what it had there: see regs_wipe
LDFLAGS += -pie -Wl,-z,relro,-z,now,-z,noexecstack
ifdef SAN
CFLAGS += -fsanitize=address,undefined -fno-omit-frame-pointer -O1
LDFLAGS += -fsanitize=address,undefined
else
CFLAGS += -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=3
CFLAGS += -fno-asynchronous-unwind-tables -fno-unwind-tables # nothing here unwinds; a debugger reads the debug information
endif
# The same code as above, so that what the tests see is what we ship; only the linker packs it tighter
ifdef RELEASE
LDFLAGS += -Wl,-z,pack-relative-relocs -Wl,--as-needed
endif
LIBS = -lm -lpthread
SRC := $(wildcard src/*/*.c)
OBJ := $(SRC:src/%.c=$(B)/%.o)

$(B)/fosta: $(OBJ)
	$(CC) $(LDFLAGS) -o $@ $^ $(LIBS)
$(B)/%.o: src/%.c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -c -o $@ $<

R = $(B)/release
release:
	+$(MAKE) B=$(R)/obj RELEASE=1 $(R)/obj/fosta
ifdef NOSTRIP # whoever packs it takes the debug information out
	cp $(R)/obj/fosta $(R)/fosta
else
	objcopy --only-keep-debug $(R)/obj/fosta $(R)/fosta.debug
	objcopy --strip-all --add-gnu-debuglink=$(R)/fosta.debug $(R)/obj/fosta $(R)/fosta
endif

# A test names the source files it needs in its first line: // uses: base/base.c draw/*.c
# They are compiled once and shared by all tests; SAN=1 keeps its own set.
TO := $(B)/$(if $(SAN),san,obj)
$(TO)/%.o: src/%.c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -c -o $@ $<
USES = $(shell head -n1 tests/test_$(T).c | sed 's,^// uses:,,')
TOBJ = $(patsubst src/%.c,$(TO)/%.o,$(wildcard $(addprefix src/,$(USES))))
ifdef T
# One that is made of another test (#include "test_jmap.c") is built anew with it
WITH := $(addprefix tests/,$(shell sed -n 's/^\#include "\(test_.*\.c\)".*/\1/p' tests/test_$(T).c))
$(TO)/tests/$(T): tests/test_$(T).c $(TOBJ) $(wildcard tests/*.h) $(WITH)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ tests/test_$(T).c $(TOBJ) $(LIBS)
test-one: $(TO)/tests/$(T)
	$(TO)/tests/$(T)
endif
# All of them: first everything is compiled (JOBS at once), then PAR tests run side by side
JOBS ?= 4
PAR ?= 3
TESTS := $(patsubst tests/test_%.c,%,$(wildcard tests/test_*.c))
test:
	@$(MAKE) -s -j$(JOBS) -k test-objects || true
	@mkdir -p $(TO)/log; rm -f $(TO)/log/*; printf '%s\n' $(TESTS) | xargs -P$(PAR) -I% sh -c \
	  '$(MAKE) -s B=$(B) SAN=$(SAN) T=% test-one >$(TO)/log/% 2>&1 && mv $(TO)/log/% $(TO)/log/%.ok || { mv $(TO)/log/% $(TO)/log/%.bad; echo "FAILED %"; grep -E "^(tests/| *line [0-9])" $(TO)/log/%.bad | head -20; grep -vE "^make" $(TO)/log/%.bad | tail -20; }'
	@echo "$$(ls $(TO)/log/*.ok 2>/dev/null | wc -l) passed, $$(ls $(TO)/log/*.bad 2>/dev/null | wc -l) failed"; ! ls $(TO)/log/*.bad >/dev/null 2>&1
test-objects: $(SRC:src/%.c=$(TO)/%.o)
clean:
	rm -rf $(B)/*

# The icon's sizes are drawn by the program's own code from packaging/icons/*.svg
PREFIX ?= /usr/local
ID = ge.fosta.Mail
DEST = $(DESTDIR)$(PREFIX)
HICOLOR = $(DEST)/share/icons/hicolor
$(B)/icons: packaging/icons.c $(B)/base/base.o $(B)/sys/brand.o $(filter $(B)/draw/% $(B)/font/%,$(OBJ))
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $^ $(LIBS)
install: release
	+$(MAKE) B=$(R)/obj RELEASE=1 $(R)/obj/icons
	$(R)/obj/icons $(B)/icon
	install -Dm755 $(R)/fosta $(DEST)/bin/fosta
	install -Dm644 packaging/$(ID).desktop $(DEST)/share/applications/$(ID).desktop
	install -Dm644 packaging/$(ID).metainfo.xml $(DEST)/share/metainfo/$(ID).metainfo.xml
	install -Dm644 packaging/fosta.1 $(DEST)/share/man/man1/fosta.1
	install -Dm644 LICENSE $(DEST)/share/licenses/fosta/LICENSE
	install -Dm644 NOTICE $(DEST)/share/licenses/fosta/NOTICE
	install -d $(DEST)/share/dbus-1/services
	sed 's#@bindir@#$(PREFIX)/bin#' packaging/$(ID).service >$(DEST)/share/dbus-1/services/$(ID).service
	for s in 16 24 32 48 64 128 256 512; do install -Dm644 $(B)/icon/$$s/$(ID).png $(HICOLOR)/$${s}x$$s/apps/$(ID).png || exit 1; done
	install -Dm644 packaging/icons/$(ID).svg $(HICOLOR)/scalable/apps/$(ID).svg
	install -Dm644 packaging/icons/$(ID)-symbolic.svg $(HICOLOR)/symbolic/apps/$(ID)-symbolic.svg

.PHONY: test test-one test-objects clean install release
-include $(OBJ:.o=.d) $(SRC:src/%.c=$(TO)/%.d)
