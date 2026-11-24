# fgos-engine — simple makefile
# Linux sandbox build: SDL2 dev files may be unpacked from the distro .deb
# without root:  SDL_PREFIX=/path/to/extracted/libsdl2-dev make
SDL_PREFIX ?= /usr
CXX      ?= g++
CXXFLAGS ?= -std=c++17 -O2 -Wall -Wextra -Wno-unused-parameter
INCLUDES  = -I$(SDL_PREFIX)/include/SDL2 -I$(SDL_PREFIX)/include \
            -I$(SDL_PREFIX)/include/$(shell uname -m)-linux-gnu -Ithird_party -Isrc
LDFLAGS  += -L/usr/lib/x86_64-linux-gnu
LDLIBS   += -l:libSDL2-2.0.so.0 -lm

SRC = src/main.cpp src/cp932.cpp src/psf.cpp src/fgf.cpp src/bmp.cpp \
      src/audio.cpp src/movie.cpp src/ogg.cpp src/text.cpp src/script.cpp \
      src/sav.cpp
OBJ = $(SRC:.cpp=.o)
BIN = fgos

all: $(BIN)

$(BIN): $(OBJ)
	$(CXX) $(LDFLAGS) -o $@ $(OBJ) $(LDLIBS)

src/%.o: src/%.cpp
	$(CXX) $(CXXFLAGS) $(INCLUDES) -c -o $@ $<

src/text.o: src/text.cpp third_party/stb_truetype.h
src/cp932.o: src/cp932.cpp src/cp932_table.inc
src/ogg.o: src/ogg.cpp third_party/stb_vorbis.c src/ogg.h

clean:
	rm -f $(OBJ) $(BIN)

.PHONY: all clean
