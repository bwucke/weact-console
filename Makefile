CXX ?= g++
PKG_CONFIG ?= pkg-config

TARGET := weact-console
SOURCES := src/main.cpp src/lcd.cpp src/keyboard.cpp src/pty.cpp
OBJECTS := $(SOURCES:.cpp=.o)

CPPFLAGS += -D_DEFAULT_SOURCE -Isrc $(shell $(PKG_CONFIG) --cflags freetype2 libudev)
CXXFLAGS ?= -O2 -g
CXXFLAGS += -std=c++17 -Wall -Wextra -Wpedantic
LDLIBS += $(shell $(PKG_CONFIG) --libs freetype2 libudev) -lutil -lpam

.PHONY: all clean install uninstall

all: $(TARGET)

$(TARGET): $(OBJECTS)
	$(CXX) $(LDFLAGS) -o $@ $^ $(LDLIBS)

src/%.o: src/%.cpp
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c -o $@ $<

clean:
	rm -f $(OBJECTS) $(TARGET)

install:
	./install.sh

uninstall:
	./uninstall.sh
