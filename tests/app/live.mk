# Used by server.sh: the whole program with tests/app/live/driver.c in place of
# its script reader, so that it takes commands one by one and says what the model holds.
B ?= build/live-app/plain
S ?= src
X ?= -O2
CF = -std=gnu23 -g -Wall -Wextra -Wshadow -Wno-missing-field-initializers -I$(S) -MMD -MP $(X)
OBJ := $(patsubst $(S)/%.c,$(B)/%.o,$(filter-out $(S)/app/script.c,$(wildcard $(S)/*/*.c)))
$(B)/driver: $(OBJ) $(B)/driver.o
	gcc $(X) -o $@.new $^ -Wl,--wrap=mail_send_instead -Wl,--wrap=engine_push_with -Wl,--wrap=op_new -Wl,--wrap=engine_take_back -lm -lpthread
	mv $@.new $@
$(B)/driver.o: tests/app/live/driver.c $(S)/app/script.c
	@mkdir -p $(@D)
	gcc $(CF) -Wno-unused-function -c -o $@ $<
$(B)/%.o: $(S)/%.c
	@mkdir -p $(@D)
	gcc $(CF) -c -o $@ $<
-include $(OBJ:.o=.d) $(B)/driver.d
