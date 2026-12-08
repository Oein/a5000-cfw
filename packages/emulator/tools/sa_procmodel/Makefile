CC ?= cc
CFLAGS ?= -O2 -Wall -Wextra

test: sa_procmodel.c test_sa_procmodel.c sa_procmodel.h
	$(CC) $(CFLAGS) -o sa_test sa_procmodel.c test_sa_procmodel.c
	./sa_test

clean:
	rm -f sa_test

.PHONY: test clean
