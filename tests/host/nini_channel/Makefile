CC ?= cc
CFLAGS ?= -O2 -std=c11 -Wall -Wextra -Werror -I../../../src/connection
DEPS = Makefile test_channel.c ../../../src/connection/nini_channel.h ../../../src/connection/nini_channel.c
BINS = test_channel
.PHONY: check clean
check: $(BINS)
	@set -e; for test in $(BINS); do ./$$test; done
	@python3 ./run_esb.py
	@python3 ./run_adapter.py
test_channel: $(DEPS)
	$(CC) $(CFLAGS) -I. -o $@ test_channel.c ../../../src/connection/nini_channel.c
clean:
	$(RM) $(BINS)
