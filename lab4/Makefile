CC      := clang
CFLAGS  := -std=c99 -Wall -pedantic -Werror
SRC_DIR := source
LIB_DIR := $(SRC_DIR)/lib64
RUNTIME := $(LIB_DIR)/libruntime.so
LDFLAGS := -L$(LIB_DIR) -lruntime
BIN     := pa4
SRCS    := $(wildcard $(SRC_DIR)/*.c)
HDRS    := $(wildcard $(SRC_DIR)/*.h)

P ?= 2
# make run MUTEX=1 добавляет --mutexl
MUTEX ?=

RESULT_DIR := result
STAGE_DIR  := $(RESULT_DIR)/pa4
ARCHIVE    := $(RESULT_DIR)/pa4.tar.gz

.PHONY: all run clean pack

all: $(BIN)

$(BIN): $(SRCS) $(HDRS) $(RUNTIME)
	$(CC) $(CFLAGS) -o $@ $(SRCS) $(LDFLAGS)

# Запуск из корня lab4. Число процессов как в ЛР 1: make run P=3
# С критической секцией: make run P=3 MUTEX=1
run: $(BIN)
	LD_LIBRARY_PATH=$(abspath $(LIB_DIR)):$$LD_LIBRARY_PATH \
	LD_PRELOAD=$(abspath $(RUNTIME)) \
	./$(BIN) $(if $(MUTEX),--mutexl,) -p $(P)

clean:
	rm -f $(BIN) events.log pipes.log
	rm -rf $(RESULT_DIR)

# Архив для отправки: result/pa4.tar.gz, внутри каталог pa4 с *.c и *.h
pack: $(BIN)
	rm -rf $(STAGE_DIR)
	mkdir -p $(STAGE_DIR)
	cp $(SRCS) $(HDRS) $(STAGE_DIR)/
	tar -czf $(ARCHIVE) -C $(RESULT_DIR) pa4
	rm -rf $(STAGE_DIR)
