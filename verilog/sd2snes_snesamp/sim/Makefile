# Simulation of the audio path. Needs Verilator (dac_test) and Icarus Verilog.
#   make            all checks
#   make sine       frequency response, needs numpy
VERILATOR ?= verilator
IVERILOG ?= iverilog
VVP ?= vvp
PYTHON ?= python3
SEEDS ?= 1 2 3 4 5 6 7 8
FRAMES ?= 150000
VPAR = -O3 -Wno-fatal -Wno-lint --x-initial 0 -DMK3 -I..

DAC_SRC = ../dac.v ../pcm_fifo.v ../resample.v

.PHONY: all dac pcm cmp sine clean
all: dac pcm cmp

obj_dac/Vdac: dac_test.cpp $(DAC_SRC) coef
	$(VERILATOR) --cc --exe --build $(VPAR) -CFLAGS -O2 --Mdir obj_dac --top-module dac $(DAC_SRC) dac_test.cpp > obj_dac.log || (cat obj_dac.log; exit 1)

# the RTL and the test look for the table in the current directory
.PHONY: coef
coef:
	@cmp -s ../fir_coef.hex fir_coef.hex || cp ../fir_coef.hex .

dac: $(SEEDS:%=run_dac_%)
run_dac_%: obj_dac/Vdac
	./obj_dac/Vdac $* $(FRAMES)

COMMON = ../../common/sd_dma.v ../../common/psram_ce.v ../../common/psram_crload.v ip_stub.v
CORE_SRC = $(COMMON) $(addprefix ../, address.v cheat.v clk_test.v ctx.v dac.v dma.v main.v mcu_cmd.v msu.v pcm_fifo.v resample.v spi.v)
CORE_OPT = --pins-inout-enables --top-module main -CFLAGS -O1

obj_pcm/Vsnesamp: core_pcm.cpp bench.h $(CORE_SRC) coef
	$(VERILATOR) --cc --exe --build $(VPAR) $(CORE_OPT) --public-flat-rw --prefix Vsnesamp --Mdir obj_pcm $(CORE_SRC) core_pcm.cpp > obj_pcm.log || (cat obj_pcm.log; exit 1)

pcm: $(SEEDS:%=run_pcm_%)
run_pcm_%: obj_pcm/Vsnesamp
	./obj_pcm/Vsnesamp $*

# base as it is but for two blocking assignments in spi.v that race in a simulation
BASE_SRC = $(COMMON) base_spi.v $(addprefix ../../sd2snes_base/, address.v bsx.v cheat.v clk_test.v ctx.v dac.v dma.v main.v mcu_cmd.v msu.v rtc.v srtc.v)

obj_base/libVbase.a: $(BASE_SRC)
	$(VERILATOR) --cc --build $(VPAR) -DBASE $(CORE_OPT) --prefix Vbase --Mdir obj_base $(BASE_SRC) > obj_base.log || (cat obj_base.log; exit 1)

base_spi.v: ../../sd2snes_base/spi.v
	sed 's/_ready_r2 = byte/_ready_r2 <= byte/' $< > $@

obj_cmp/Vsnesamp: core_cmp.cpp bench.h $(CORE_SRC) coef obj_base/libVbase.a
	$(VERILATOR) --cc --exe --build $(VPAR) $(CORE_OPT) -CFLAGS -I../obj_base -LDFLAGS ../obj_base/libVbase.a --prefix Vsnesamp --Mdir obj_cmp $(CORE_SRC) core_cmp.cpp > obj_cmp.log || (cat obj_cmp.log; exit 1)

CLOCKS ?= 600000
cmp: $(SEEDS:%=run_cmp_%)
run_cmp_%: obj_cmp/Vsnesamp
	./obj_cmp/Vsnesamp $* $(CLOCKS)

sine: obj_dac/Vdac
	$(PYTHON) sine.py

clean:
	rm -rf obj_dac obj_dac.log obj_pcm obj_pcm.log obj_base obj_base.log obj_cmp obj_cmp.log base_spi.v fir_coef.hex *.vvp
