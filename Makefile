CXX      ?= clang++
CXXFLAGS ?= -std=c++17 -O2 -Wall -Wextra

r3d2dng: r3d2dng.cpp
	$(CXX) $(CXXFLAGS) -o $@ $<

app:
	./build_app.sh

clean:
	rm -f r3d2dng
	rm -rf "R3D to DNG.app"

.PHONY: app clean
