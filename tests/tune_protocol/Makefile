CC ?= cc
CFLAGS ?= -std=c11 -Wall -Wextra -Werror -pedantic
ROBA_SCROLL_MODULE_DIR ?= ../zmk-input-processor-roba-scroll
CPPFLAGS += -I../../src -I../../include -I$(ROBA_SCROLL_MODULE_DIR)/include

TARGET := test_tune_protocol

.PHONY: clean test

test: $(TARGET)
	./$(TARGET)

$(TARGET): test_tune_protocol.c ../../src/roba_tune_protocol.h
	$(CC) $(CPPFLAGS) $(CFLAGS) test_tune_protocol.c -o $(TARGET)

clean:
	rm -f $(TARGET) $(TARGET).exe
