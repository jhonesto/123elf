CC      = clang
AR      = ar
CFLAGS  = -arch arm64 -std=c11 -O2 -Wall -Wextra -Wno-unused-parameter -I. -I../ttydraw
TTYFLAGS = -arch arm64 -O2 -Wno-macro-redefined -Wno-unused-parameter -Wno-sign-compare -Wno-deprecated-non-prototype -I../ttydraw
LDFLAGS = -arch arm64
LDLIBS  = -lncurses -lm

BUILD   = build
TTYDIR  = ../ttydraw

TTY_SRCS = attr.c box.c canvas.c charset.c conic.c frame.c line.c string.c transfrm.c triangle.c
TTY_OBJS = $(addprefix $(BUILD)/ttydraw/,$(TTY_SRCS:.c=.o))

CORE_SRCS = sheet.c formula.c fileio.c
CORE_OBJS = $(addprefix $(BUILD)/,$(CORE_SRCS:.c=.o))

APP_SRCS  = graph.c ui.c main.c
APP_OBJS  = $(addprefix $(BUILD)/,$(APP_SRCS:.c=.o))

TARGET    = 123-mac
TEST_BIN  = $(BUILD)/test_123

.PHONY: all ttydraw test clean

all: $(TARGET)

ttydraw: $(BUILD)/libttydraw.a

$(BUILD)/ttydraw/%.o: $(TTYDIR)/%.c
	@mkdir -p $(@D)
	$(CC) $(TTYFLAGS) -c $< -o $@

$(BUILD)/libttydraw.a: $(TTY_OBJS)
	$(AR) rcs $@ $^

$(BUILD)/%.o: %.c sheet.h formula.h fileio.h graph.h ui.h
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -c $< -o $@

$(TARGET): $(CORE_OBJS) $(APP_OBJS) $(BUILD)/libttydraw.a
	$(CC) $(LDFLAGS) $^ -o $@ $(LDLIBS)

test: $(CORE_OBJS) $(BUILD)/graph.o $(BUILD)/libttydraw.a test_123.c
	$(CC) $(CFLAGS) test_123.c $(CORE_OBJS) $(BUILD)/graph.o $(BUILD)/libttydraw.a -o $(TEST_BIN) $(LDLIBS)
	./$(TEST_BIN)

clean:
	rm -rf $(BUILD) $(TARGET)
