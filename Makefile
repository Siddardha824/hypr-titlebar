PLUGIN_NAME = hypr-titlebar
TARGET = $(PLUGIN_NAME).so
SRCS = src/main.cpp src/titlebar.cpp

CXX ?= g++
PKG_CONFIG ?= pkg-config
HYPRLAND_CFLAGS := $(shell $(PKG_CONFIG) --cflags hyprland)
CAIRO_CFLAGS := $(shell $(PKG_CONFIG) --cflags pangocairo cairo)
CAIRO_LIBS := $(shell $(PKG_CONFIG) --libs pangocairo cairo)

CXXFLAGS ?= -O2 -Wall
ALL_CXXFLAGS = -shared -fPIC --no-gnu-unique -std=c++23 $(CXXFLAGS) $(HYPRLAND_CFLAGS) $(CAIRO_CFLAGS)

all: $(TARGET)

$(TARGET): $(SRCS) src/theme.hpp src/window_ops.hpp src/csd.hpp src/titlebar.hpp
	$(CXX) $(ALL_CXXFLAGS) $(SRCS) -o $(TARGET) $(CAIRO_LIBS) $(LDFLAGS)

clean:
	rm -f $(TARGET)

.PHONY: all clean
