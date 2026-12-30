# The dumper for letters.py: make -f tests/letters/build.mk (inside nix develop ~/.cache/fosta-dev)
B ?= build/letters
F = -std=gnu23 -O2 -g -Wall -Wextra -Wshadow -Wno-missing-field-initializers -Isrc -MMD -MP
O = $(patsubst src/%.c,$(B)/o/%.o,$(wildcard src/base/base.c src/base/loop.c src/sys/box.c src/sys/box_lock.c src/draw/*.c src/font/*.c src/html/*.c))
$(B)/dump: $(O) $(B)/o/dump.o
	gcc -o $@ $^ -lm -lpthread
$(B)/o/dump.o: tests/letters/dump.c
	@mkdir -p $(@D)
	gcc $(F) -c -o $@ $<
$(B)/o/%.o: src/%.c
	@mkdir -p $(@D)
	gcc $(F) -c -o $@ $<
-include $(O:.o=.d) $(B)/o/dump.d
