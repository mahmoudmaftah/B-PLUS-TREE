CXX ?= g++
CXXFLAGS ?= -O3 -march=native -std=c++17 -Wall
LDLIBS += -pthread

HEADERS := $(wildcard include/*.h)
TESTS := build/tree_test build/filtered_index_test

.PHONY: all test clean
all: $(TESTS) build/filtered_search build/tree

test: $(TESTS)
	./build/tree_test
	./build/filtered_index_test

build/%: tests/%.cpp $(HEADERS) | build
	$(CXX) $(CXXFLAGS) -o $@ $< $(LDLIBS)

build/%: bench/%.cpp $(HEADERS) | build
	$(CXX) $(CXXFLAGS) -o $@ $< $(LDLIBS)

build:
	mkdir build

clean:
	rm -rf build
