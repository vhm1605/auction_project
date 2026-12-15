.PHONY: all clean

all:
	cmake -S . -B build
	cmake --build build -j

clean:
	cmake -E remove_directory build
