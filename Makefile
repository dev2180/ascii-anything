CFLAGS ?= -O3 -march=native -ffast-math -Wall -Wextra

aa: src/aa.c
	$(CC) $(CFLAGS) $< -o $@ -lm -lz

test: aa
	python3 tests/check.py

clean:
	rm -f aa

.PHONY: test clean
