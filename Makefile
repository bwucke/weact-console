CXX ?= g++
PKG_CONFIG ?= pkg-config

TARGET := weact-console
SOURCES := main.cpp lcd.cpp keyboard.cpp pty.cpp
OBJECTS := $(SOURCES:.cpp=.o)

CPPFLAGS += $(shell $(PKG_CONFIG) --cflags freetype2 libudev)
CXXFLAGS ?= -O2 -g
CXXFLAGS += -std=c++17 -Wall -Wextra -Wpedantic
LDLIBS += $(shell $(PKG_CONFIG) --libs freetype2 libudev) -lutil

.PHONY: all clean install uninstall

all: $(TARGET)

$(TARGET): $(OBJECTS)
	$(CXX) $(LDFLAGS) -o $@ $^ $(LDLIBS)

%.o: %.cpp
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c -o $@ $<

clean:
	rm -f $(OBJECTS) $(TARGET)

install:
	./install.sh

uninstall:
	./uninstall.sh
