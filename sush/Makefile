CXX      ?= g++
CXXFLAGS ?= -O2
CXXFLAGS += -std=c++17 -Wall -Wextra
PREFIX   ?= /usr/local

SRC := $(wildcard src/*.cpp)
OBJ := $(SRC:src/%.cpp=build/%.o)

sush: $(OBJ)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $^

build/%.o: src/%.cpp $(wildcard src/*.hpp)
	@mkdir -p build
	$(CXX) $(CXXFLAGS) -c -o $@ $<

test: sush
	bash tests/run.sh ./sush
	python3 tests/interactive.py ./sush

install: sush
	install -Dm755 sush $(DESTDIR)$(PREFIX)/bin/sush

clean:
	rm -rf build sush

.PHONY: test install clean
