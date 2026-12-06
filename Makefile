# Digimon World (PS1, decomp jype0/dw_decomp, versión jp) -> Nintendo 3DS:  make  ->  dw1.3dsx
# Pasos: tools_patch_src.py (gamesrc/), compilar, tools/layout_ld.py (ld/3dsx.ld, gen/ovl_table.c), enlazar.
DEVKITPRO ?= /opt/devkitpro
DECOMP    ?= ../dw_decomp
# (los scripts de tools/ usan la misma decompilación)
export DW_DECOMP := $(abspath $(DECOMP))
CC  := $(DEVKITPRO)/devkitARM/bin/arm-none-eabi-gcc
CXX := $(DEVKITPRO)/devkitARM/bin/arm-none-eabi-g++
CTRU := $(DEVKITPRO)/libctru
TOOLS := $(DEVKITPRO)/tools/bin
B := build/3ds

ARCH := -march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft -mword-relocations
OPT  := -O2 -ffunction-sections -fdata-sections -fno-strict-aliasing -fwrapv
INT  := -U__INT32_TYPE__ -D__INT32_TYPE__=int -U__UINT32_TYPE__ "-D__UINT32_TYPE__=unsigned int"

# the decompiled code has undefined behaviour the PS1 compiler tolerated: without these, GCC -O2 "proves"
# impossible ranges and drops code (script_interp.c: black screen after naming the player)
GAME_SAFE := -fno-tree-vrp -fno-aggressive-loop-optimizations -fno-delete-null-pointer-checks
GAME_SRC := $(filter-out src/main/_psstart.c,$(shell cat game_sources.txt))
GAME_CF  := $(ARCH) $(OPT) -fsigned-char -w -std=gnu99 -fno-builtin $(GAME_SAFE) -fexec-charset=CP932 -finput-charset=UTF-8 \
            -DLANGUAGE_C -DVERSION_JP -Dmain=game_main -Iinc -Iinc/psyq -D_end=port_end -D_stack_addr=port_stack_addr \
            -D_stack_size=port_stack_size -I$(DECOMP)/include -I$(DECOMP)/build/jp/psx/generated $(INT) -include port_psx.h
SHIM_CF  := $(ARCH) $(OPT) -fsigned-char -Wall -std=gnu11 -Ishim/psyq -idirafter inc/psyq -Iinc $(INT)
UNAI_CF  := $(ARCH) $(OPT) -O3 -w -DPORT_GPU_THREAD -D_3DS -DARM11 -DREARMED -DUSE_GPULIB=1 -DGPULIB_USE_MMAP=0 -DGPU_UNAI_USE_FLOATMATH \
            -DGPU_UNAI_USE_FLOAT_DIV_MULTINV -Ipr/include -Ipr/plugins/gpulib -Ipr/frontend -Ipr -Ishim/psyq
RT_CF    := $(ARCH) $(OPT) -Wall -std=gnu11 -D__3DS__ -I$(CTRU)/include -Ishim/psyq -I$(B)/shader -Ipr/plugins/gpulib -Ipr/include -Ipr

GAME_OBJ := $(patsubst %.c,$(B)/game/%.o,$(GAME_SRC)) $(B)/ui/panel.o $(B)/ui/prueba.o
SHIM_OBJ := $(patsubst shim/psyq/%.c,$(B)/shim/%.o,$(wildcard shim/psyq/*.c)) $(patsubst snd/%.c,$(B)/snd/%.o,$(wildcard snd/*.c))
UNAI_OBJ := $(B)/unai/gpu.o $(B)/unai/prim.o $(B)/unai/gpulib_if.o $(B)/unai/old_if.o $(B)/unai/gpu_arm.o $(B)/unai/glue.o
RT_OBJ   := $(B)/shader/gpu_hw_shbin.o $(patsubst rt/%.c,$(B)/rt/%.o,$(wildcard rt/*.c)) $(patsubst rt/%.s,$(B)/rt/%.o,$(wildcard rt/*.s)) $(B)/gen/ovl_table.o $(B)/gen/esp_records.o

# dónde carga la PS1 cada overlay (config/jp/<ovl>.yaml): <ovl>_START = port_lowram + (dirección - 0x80000000)
OVL_AT := btl:52AE0 dget:80800 doo2:70000 dooa:80000 eab:60000 endi:60000 evl:60000 fish:70000 kar:53800 \
          mov:10000 murd:7C000 std:52AE0 trn:88800 trn2:88800 vs:52AE0
DEFSYMS := $(foreach o,$(OVL_AT),-Wl,--defsym=$(word 1,$(subst :, ,$(o)))_START=port_lowram+0x$(word 2,$(subst :, ,$(o))))

all: dw1.3dsx

$(B)/game/%.o: gamesrc/%.c
	@mkdir -p $(dir $@)
	@$(CC) $(GAME_CF) -MMD -c $< -o $@
$(B)/ui/%.o: ui/%.c
	@mkdir -p $(dir $@)
	@$(CC) $(GAME_CF) -fexec-charset=UTF-8 -MMD -c $< -o $@
$(B)/shim/%.o: shim/psyq/%.c
	@mkdir -p $(dir $@)
	$(CC) $(SHIM_CF) -MMD -c $< -o $@
$(B)/snd/%.o: snd/%.c
	@mkdir -p $(dir $@)
	$(CC) $(SHIM_CF) -MMD -c $< -o $@
$(B)/unai/gpu.o: pr/plugins/gpulib/gpu.c
	@mkdir -p $(dir $@); $(CC) $(UNAI_CF) -c $< -o $@
$(B)/unai/prim.o: pr/plugins/gpulib/prim.c
	@mkdir -p $(dir $@); $(CC) $(UNAI_CF) -c $< -o $@
$(B)/unai/glue.o: shim/gpu/glue.c
	@mkdir -p $(dir $@); $(CC) $(UNAI_CF) -c $< -o $@
# Unai's renderer_* become unai_renderer_*: rt/gpu_hw.c chooses between the chip and Unai
UNAI_REN := $(foreach f,do_cmd_list init finish sync_ecmds update_caches flush_queues set_interlace set_config notify_screen_change,-Drenderer_$(f)=unai_renderer_$(f))
$(B)/unai/gpulib_if.o: pr/plugins/gpu_unai/gpulib_if.cpp
	@mkdir -p $(dir $@); $(CXX) $(UNAI_CF) $(UNAI_REN) -fno-rtti -fno-exceptions -c $< -o $@
$(B)/unai/old_if.o: pr/plugins/gpu_unai/old/if.cpp
	@mkdir -p $(dir $@); $(CXX) $(UNAI_CF) -fno-rtti -fno-exceptions -c $< -o $@
$(B)/unai/gpu_arm.o: pr/plugins/gpu_unai/gpu_arm.S
	@mkdir -p $(dir $@); $(CC) $(UNAI_CF) -c $< -o $@
# the shader: picasso -> .shbin -> bin2s (gpu_hw_shbin, gpu_hw_shbin_size)
$(B)/shader/gpu_hw_shbin.s $(B)/shader/gpu_hw_shbin.h: rt/shader/gpu_hw.v.pica
	@mkdir -p $(B)/shader
	$(TOOLS)/picasso -o $(B)/shader/gpu_hw.shbin $<
	cd $(B)/shader && $(TOOLS)/bin2s -H gpu_hw_shbin.h gpu_hw.shbin > gpu_hw_shbin.s
$(B)/shader/gpu_hw_shbin.o: $(B)/shader/gpu_hw_shbin.s
	$(CC) $(ARCH) -c $< -o $@
$(B)/rt/gpu_hw.o: $(B)/shader/gpu_hw_shbin.h
$(B)/rt/%.o: rt/%.c
	@mkdir -p $(dir $@)
	$(CC) $(RT_CF) -MMD -c $< -o $@
$(B)/rt/%.o: rt/%.s
	@mkdir -p $(dir $@)
	$(CC) $(ARCH) -c $< -o $@
$(B)/gen/%.o: gen/%.c
	@mkdir -p $(dir $@)
	$(CC) $(RT_CF) -c $< -o $@

# the Spanish patch's data records (needs the patched disc's files, see tools/esp.py)
# (se regenera solo con DW_PATCHED=<carpeta con los archivos del disco parcheado>; si no, queda el que viene en el
#  repositorio, que solo tiene posiciones: los bytes se leen del disco de cada uno al arrancar)
gen/esp_records.c: ld/3dsx.ld tools/esp.py
	@if [ -n "$(DW_PATCHED)" ]; then python3 tools/esp.py "$(DW_PATCHED)"; else echo "gen/esp_records.c: se usa el del repositorio"; touch $@; fi

# the PS1 layout of the game's variables: needs the game objects
ld/3dsx.ld gen/ovl_table.c: $(GAME_OBJ) tools/layout_ld.py
	python3 tools/layout_ld.py

dw1.elf: $(GAME_OBJ) $(SHIM_OBJ) $(UNAI_OBJ) $(RT_OBJ) ld/3dsx.ld
	$(CC) $(ARCH) -specs=ld/dw1.specs -Wl,--gc-sections -Wl,-Map,dw1.map $(DEFSYMS) \
	    $(GAME_OBJ) $(SHIM_OBJ) $(UNAI_OBJ) $(RT_OBJ) \
	    -L$(CTRU)/lib -Wl,--start-group -lstdc++ -lcitro3d -lctru -lm -lsysbase -lc -lgcc -Wl,--end-group -o $@

dw1.smdh: icon.png
	$(TOOLS)/smdhtool --create "Digimon World" "Port nativo de PS1" "port digimon 3ds" icon.png $@

# --- la versión instalable (.cia, con FBI): ícono, cartel del menú HOME (meta/) y makerom/bannertool
#     (de Project_CTR y bannertool; en el PATH o indicadas con MAKEROM=... BANNERTOOL=...)
MAKEROM ?= makerom
BANNERTOOL ?= bannertool
$(B)/cia.smdh: meta/icon.png
	$(BANNERTOOL) makesmdh -s "Digimon World" -l "Port nativo de PS1 para 3DS" -p "port digimon 3ds" -i meta/icon.png -o $@
$(B)/cia.bnr: meta/banner.png meta/banner.wav
	$(BANNERTOOL) makebanner -i meta/banner.png -a meta/banner.wav -o $@
dw1.cia: dw1.elf $(B)/cia.smdh $(B)/cia.bnr meta/dw1.rsf
	$(MAKEROM) -f cia -o $@ -elf dw1.elf -rsf meta/dw1.rsf -icon $(B)/cia.smdh -banner $(B)/cia.bnr -target t -DAPP_ENCRYPTED=false
cia: dw1.cia

dw1.3dsx: dw1.elf dw1.smdh
	$(TOOLS)/3dsxtool $< $@ --smdh=dw1.smdh

clean:
	rm -rf $(B) dw1.elf dw1.3dsx dw1.map dw1.smdh
.PHONY: all clean
-include $(shell find $(B) -name "*.d" 2>/dev/null)
