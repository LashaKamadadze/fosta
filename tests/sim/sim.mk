# make -f tests/sim/sim.mk [O=build/sim]        makes O/sim. S: where src/ is, for a copy with a mistake in it (mutate.sh)
O ?= build/sim
S ?= src
X ?= -O2
CF = -std=gnu23 -g -Wall -Wextra -Wshadow -Wno-missing-field-initializers -I$(S) -Itests/sim '-DSIM_DIR="$(CURDIR)/tests/sim"' -MMD -MP $(X)
OBJ := $(patsubst $(S)/%.c,$(O)/%.o,$(filter-out $(S)/app/script.c $(S)/app/main.c,$(wildcard $(S)/*/*.c)))
OWN := $(patsubst tests/sim/%.c,$(O)/sim/%.o,$(wildcard tests/sim/*.c))
WRAP := $(addprefix -Wl$(shell printf ,)--wrap=,$(shell cat tests/sim/wraps.txt))
$(O)/sim/sim: $(OBJ) $(O)/main.o $(OWN) tests/sim/wraps.txt tests/sim/pure.txt tests/sim/sim.mk
	tests/sim/names.sh $(O)
	gcc $(X) -o $@ $(OBJ) $(O)/main.o $(OWN) $(WRAP) -lm -lpthread
$(O)/main.o: $(S)/app/main.c
	@mkdir -p $(@D)
	gcc $(CF) -Dmain=fosta_main -Wno-missing-prototypes -c -o $@ $<
$(O)/sim/%.o: tests/sim/%.c
	@mkdir -p $(@D)
	gcc $(CF) -Wno-unused-function -Wno-nonnull-compare -c -o $@ $<
$(O)/%.o: $(S)/%.c
	@mkdir -p $(@D)
	gcc $(CF) -c -o $@ $<
-include $(OBJ:.o=.d) $(OWN:.o=.d) $(O)/main.d
