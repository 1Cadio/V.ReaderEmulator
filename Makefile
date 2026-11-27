# Headless Linux test harness (boots the firmware, dumps screens as PPM).
SRC = $(addprefix src/,jmp.c cart.c arm.c soc.c fmi.c apu.c fatfs.c install.c machine.c util.c main_headless.c)
build/vrhead: $(SRC) src/*.h
	mkdir -p build
	$(CC) -O2 -g -Wall -Wno-unused-function -o $@ $(SRC)
windows:
	./build_win.sh
clean:
	rm -rf build
