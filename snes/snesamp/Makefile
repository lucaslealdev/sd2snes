# Diagnostic ROM for the SNESAMP player (src/snesamp.c). Copy it to a folder
# with music on the SD card and start it like a game.
AS = 64tass
CHKSUM = ../../utils/sneschksum

snesamp-diag.sfc: diag.asm ../skin/font.chr
	@test -x $(CHKSUM) || { echo "$(CHKSUM) not found, run 'make -C ../../utils' first"; exit 1; }
	$(AS) --m65816 -C -a -q -f -o $@ -l diag.lbl $<
	$(CHKSUM) $@

clean:
	rm -f snesamp-diag.sfc diag.lbl

.PHONY: clean
