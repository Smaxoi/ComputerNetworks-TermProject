# 使用 MinGW-w64 g++ 編譯：mingw32-make
CXX      := g++
CXXFLAGS := -std=c++17 -O2 -Wall -Wextra
LDFLAGS  := -municode -static
LDLIBS   := -lws2_32
SRC      := $(wildcard src/*.cpp)
TARGET   := webdl.exe

$(TARGET): $(SRC) $(wildcard src/*.h)
	$(CXX) $(CXXFLAGS) $(SRC) -o $(TARGET) $(LDFLAGS) $(LDLIBS)

clean:
	del /Q $(TARGET)
