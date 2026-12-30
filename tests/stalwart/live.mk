# Used by run.sh: the live test, in O, with the flags X
O ?= build/live/plain
T ?= live
X ?= -O2
CF = -std=gnu23 -g -Wall -Wextra -Wshadow -Wno-missing-field-initializers -Isrc -MMD -MP $(X)
S = $(wildcard $(patsubst %,src/%,$(shell sed -n '1s!^// uses:!!p' tests/stalwart/$(T).c)))
OBJ = $(S:src/%.c=$(O)/%.o)
$(O)/$(T): $(OBJ) $(O)/$(T).o
	gcc $(X) -o $@ $^ -lm -lpthread
$(O)/$(T).o: tests/stalwart/$(T).c
	@mkdir -p $(@D)
	gcc $(CF) -c -o $@ $<
$(O)/%.o: src/%.c
	@mkdir -p $(@D)
	gcc $(CF) -c -o $@ $<
-include $(OBJ:.o=.d) $(O)/$(T).d
