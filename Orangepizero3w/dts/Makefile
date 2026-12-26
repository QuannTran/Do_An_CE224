# Makefile — Biên dịch Device Tree Overlays (.dts -> .dtbo) cho Allwinner A733
DTC   := dtc
FLAGS := -@ -I dts -O dtb -Wno-unit_address_vs_reg

DTBOS := ce224-gpio-keys.dtbo ce224-ds3231-rtc.dtbo ce224-panel-ili9342.dtbo

.PHONY: all clean

all: $(DTBOS)

%.dtbo: %.dts
	$(DTC) $(FLAGS) -o $@ $<

clean:
	rm -f $(DTBOS)
