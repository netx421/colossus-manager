CXX      := g++
CXXFLAGS := -std=c++17 -O2 -Wall -Wextra -g

PKG := gtk+-3.0 gio-2.0 gobject-2.0 glib-2.0

INCLUDES := $(shell pkg-config --cflags $(PKG))
LIBS     := $(shell pkg-config --libs $(PKG))

TARGET := manager
SRC    := main.cpp

all: $(TARGET)

$(TARGET): $(SRC)
	$(CXX) $(CXXFLAGS) $(INCLUDES) $(SRC) -o $(TARGET) $(LIBS)

clean:
	rm -f $(TARGET)

run: all
	./$(TARGET)
