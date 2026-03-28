CC      = gcc
CFLAGS  = -Wall -Wextra -std=c11 -g -D_GNU_SOURCE

# ---- Phase 1 ----
TEST1  = test_phase1
OBJS1  = file_handler.o test_phase1.o

# ---- Phase 2 ----
TEST2  = test_phase2
OBJS2  = file_handler.o change_detect.o test_phase2.o

# ---- Phase 3 ----
TEST3  = test_phase3
OBJS3  = monitor.o test_phase3.o

.PHONY: all clean test1 test2 test3

all: $(TEST1) $(TEST2) $(TEST3)

$(TEST1): $(OBJS1)
	$(CC) $(CFLAGS) -o $@ $^

$(TEST2): $(OBJS2)
	$(CC) $(CFLAGS) -o $@ $^

$(TEST3): $(OBJS3)
	$(CC) $(CFLAGS) -o $@ $^

%.o: %.c
	$(CC) $(CFLAGS) -c -o $@ $<

# Smoke tests
test1: $(TEST1)
	./$(TEST1) .

test2: $(TEST2)
	@echo "--- Run 1: expect all NEW ---"
	./$(TEST2) . /tmp/backup_snapshot.txt
	@echo ""
	@echo "--- Run 2: expect zero changes ---"
	./$(TEST2) . /tmp/backup_snapshot.txt

test3: $(TEST3)
	./$(TEST3) 80 10 5

clean:
	rm -f *.o $(TEST1) $(TEST2) $(TEST3)