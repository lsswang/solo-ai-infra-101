CXX      ?= g++
CXXFLAGS ?= -std=c++17 -O2 -Wall -Wextra
LDLIBS   := -lsqlite3
OUT      := out

CORE_SRC := src/core.cpp src/gen.cpp
CORE_OBJ := $(patsubst src/%.cpp,$(OUT)/%.o,$(CORE_SRC))
APP_OBJ  := $(OUT)/approval.o

.PHONY: all test bench clean

all: $(OUT)/test_core $(OUT)/test_approval $(OUT)/bench

$(OUT)/%.o: src/%.cpp | $(OUT)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(OUT)/test_core: $(CORE_OBJ) $(OUT)/test_core.o
	$(CXX) $(CXXFLAGS) $^ -o $@

$(OUT)/test_approval: src/approval.cpp src/test_approval.cpp | $(OUT)
	$(CXX) $(CXXFLAGS) $^ $(LDLIBS) -o $@

$(OUT)/bench: $(CORE_OBJ) $(OUT)/bench.o
	$(CXX) $(CXXFLAGS) $^ -o $@

$(OUT):
	mkdir -p $(OUT)

test: $(OUT)/test_core $(OUT)/test_approval
	./$(OUT)/test_core
	./$(OUT)/test_approval

bench: $(OUT)/bench
	taskset -c 0 ./$(OUT)/bench

clean:
	rm -f $(OUT)/*.o $(OUT)/test_core $(OUT)/test_approval $(OUT)/bench
