# Compiler and flags
CC = gcc
CFLAGS = -Wall -g -std=c99

# Source files
STORAGE_SRCS = storage_mgr.c
BUFFER_SRCS = buffer_mgr.c buffer_mgr_stat.c
RECORD_SRCS = record_mgr.c rm_serializer.c
BTREE_SRCS = btree_mgr.c
EXPR_SRCS = expr.c
ERROR_SRCS = dberror.c

# Object files
STORAGE_OBJS = $(STORAGE_SRCS:.c=.o)
BUFFER_OBJS = $(BUFFER_SRCS:.c=.o)
RECORD_OBJS = $(RECORD_SRCS:.c=.o)
BTREE_OBJS = $(BTREE_SRCS:.c=.o)
EXPR_OBJS = $(EXPR_SRCS:.c=.o)
ERROR_OBJS = $(ERROR_SRCS:.c=.o)

ALL_OBJS = $(STORAGE_OBJS) $(BUFFER_OBJS) $(RECORD_OBJS) $(BTREE_OBJS) $(EXPR_OBJS) $(ERROR_OBJS)

# Test executables
TEST_BTREE = test_assign4_1
TEST_EXPR = test_expr

# Default target
all: $(TEST_BTREE) $(TEST_EXPR)

# B-tree test
$(TEST_BTREE): $(TEST_BTREE).o $(ALL_OBJS)
	$(CC) $(CFLAGS) -o $@ $^

# Expression test
$(TEST_EXPR): $(TEST_EXPR).o $(ALL_OBJS)
	$(CC) $(CFLAGS) -o $@ $^

# Compile object files
%.o: %.c
	$(CC) $(CFLAGS) -c $< -o $@

# Clean
clean:
	rm -f *.o $(TEST_BTREE) $(TEST_EXPR) *.bin testidx

# Run tests
run: $(TEST_BTREE)
	./$(TEST_BTREE)

run_expr: $(TEST_EXPR)
	./$(TEST_EXPR)

run_all: $(TEST_BTREE) $(TEST_EXPR)
	@echo "=== Running B-tree tests ==="
	./$(TEST_BTREE)
	@echo ""
	@echo "=== Running expression tests ==="
	./$(TEST_EXPR)

# Help
help:
	@echo "Available targets:"
	@echo "  all       - Build all tests (B-tree and expression)"
	@echo "  run       - Build and run B-tree tests"
	@echo "  run_expr  - Build and run expression tests"
	@echo "  run_all   - Build and run all tests"
	@echo "  clean     - Remove all object files and executables"
	@echo "  help      - Show this help message"

.PHONY: all clean run run_expr run_all help
