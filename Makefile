CC      = gcc
CFLAGS  = -Wall -Wextra -std=c11 -g -D_GNU_SOURCE

# Shared object files
COMMON  = file_handler.o change_detect.o monitor.o backup.o logger.o

# ---- Phase 1 ----
TEST1   = test_phase1
OBJS1   = file_handler.o test_phase1.o

# ---- Phase 2 ----
TEST2   = test_phase2
OBJS2   = file_handler.o change_detect.o test_phase2.o

# ---- Phase 3 ----
TEST3   = test_phase3
OBJS3   = monitor.o logger.o test_phase3.o

# ---- Phase 4 ----
TEST4   = test_phase4
OBJS4   = $(COMMON) test_phase4.o

# ---- Phase 5: final integrated binary ----
BACKUP  = backup
OBJS5   = $(COMMON) main.o

.PHONY: all clean test1 test2 test3 test4

all: $(TEST1) $(TEST2) $(TEST3) $(TEST4) $(BACKUP)

$(TEST1): $(OBJS1)
	$(CC) $(CFLAGS) -o $@ $^

$(TEST2): $(OBJS2)
	$(CC) $(CFLAGS) -o $@ $^

$(TEST3): $(OBJS3)
	$(CC) $(CFLAGS) -o $@ $^

$(TEST4): $(OBJS4)
	$(CC) $(CFLAGS) -o $@ $^

$(BACKUP): $(OBJS5)
	$(CC) $(CFLAGS) -o $@ $^

%.o: %.c
	$(CC) $(CFLAGS) -c -o $@ $<

# ---- Smoke tests ----
test1: $(TEST1)
	./$(TEST1) .

test2: $(TEST2)
	@rm -f /tmp/snap2.txt
	@echo "--- Run 1: all NEW ---"
	./$(TEST2) . /tmp/snap2.txt
	@echo "--- Run 2: zero changes ---"
	./$(TEST2) . /tmp/snap2.txt

test3: $(TEST3)
	./$(TEST3) 80 10 5

test4: $(TEST4)
	@mkdir -p /tmp/backup_dest4
	@rm -f /tmp/snap4.txt
	@echo "--- Run 1 ---"
	./$(TEST4) . /tmp/backup_dest4 /tmp/snap4.txt
	@echo "--- Run 2: nothing to copy ---"
	./$(TEST4) . /tmp/backup_dest4 /tmp/snap4.txt

# Run the integrated backup for 2 cycles then quit
test5: $(BACKUP)
	@mkdir -p /tmp/backup_dest5
	@rm -f /tmp/snap5.txt /tmp/backup.log
	timeout 25 ./backup . /tmp/backup_dest5 /tmp/snap5.txt /tmp/backup.log 80 10 500 || true
	@echo "--- Log output ---"
	@cat /tmp/backup.log

clean:
	rm -f *.o $(TEST1) $(TEST2) $(TEST3) $(TEST4) $(BACKUP)