CFLAGS ?= -O2 -std=gnu11 -Wall -Wno-unused-function -I. -I../../firmware/rp2350/src
all: sst_run trdump_sim sdapi_test
# z80.c is copied next to the host z80_mem.h: a quoted include is resolved relative to the including file first
sst_run: sst_run.c ../../firmware/rp2350/src/z80.c z80_mem.h ../../firmware/rp2350/src/z80.h
	cp ../../firmware/rp2350/src/z80.c z80_core.c
	$(CC) $(CFLAGS) -o $@ sst_run.c z80_core.c
	rm -f z80_core.c
trdump_sim: trdump_sim.c ../../firmware/rp2350/src/z80.c z80_mem.h ../../firmware/rp2350/src/z80.h
	cp ../../firmware/rp2350/src/z80.c z80_core.c
	$(CC) $(CFLAGS) -o $@ trdump_sim.c z80_core.c
	rm -f z80_core.c
# sd_list_bin() is cut out of the ESP32's sd.c (the rest of that file needs ESP-IDF); MOUNT becomes the test directory
sdapi_test: sdapi_test.c ../../firmware/rp2350/src/sdapi.c ../../firmware/rp2350/src/sjis_tab.h ../../firmware/esp32c3/main/sd.c
	sed -n '/^int sd_list_bin(/,/^}/p' ../../firmware/esp32c3/main/sd.c | sed 's/MOUNT "%s"/"%s%s", MOUNT_PREFIX/' > sd_list_bin.inc
	$(CC) $(CFLAGS) -Istub -o $@ sdapi_test.c
	rm -f sd_list_bin.inc
clean:
	rm -f sst_run trdump_sim sdapi_test
