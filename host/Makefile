# Host (Linux) AmiBackup: the CLI (plain gcc) and the window (needs libsdl2-dev).
# The same engine as on the Amiga, on Linux directories; Amiga protection
# bits and comments live in extended attributes (see plat_host.c).
CORE = util report pattern job select bio catalog archive repo backup restore sched schedui clib cli build
CORESRC = $(addprefix ../src/,$(addsuffix .c,$(CORE)))
SRCS = $(CORESRC) plat_host.c amiga_shim.c host_rdargs.c host_main.c
CFLAGS = -O2 -g -Wall -Wno-pointer-sign -Wno-format -Wno-format-security -Wno-stringop-truncation \
         -Wno-builtin-declaration-mismatch \
         -DAMIBACKUP_HOST=1 -I . -I inc -I ../src
all: amibackup

amibackup: $(SRCS) $(wildcard ../src/*.h) amiga_compat.h
	gcc $(CFLAGS) -o amibackup $(SRCS)

# Linux window: the Amiga GUI source (../src/gui.c) on the Intuition /
# GadTools layer over SDL2 in gui/.  With arguments it is the CLI.
STRINGS_H = ../src/amibackup_strings.h
GSRCS  = $(CORESRC) ../src/gui.c ../src/gadwin.c ../src/seltree.c plat_host.c amiga_shim.c host_rdargs.c host_locale.c \
         host_main.c gui/host_gui.c gui/host_gadtools.c gui/host_req.c gui/host_guimain.c
GHDRS  = $(wildcard gui/*.h) $(wildcard ../src/*.h) $(STRINGS_H)
SDL_CFLAGS := $(shell sdl2-config --cflags 2>/dev/null)
SDL_LIBS   := $(shell sdl2-config --libs 2>/dev/null)
GOBJ   = gobj
GOBJS  = $(addprefix $(GOBJ)/,$(notdir $(GSRCS:.c=.o)))
GFLAGS = -O2 -g -Wall -Wno-pointer-sign -Wno-format -Wno-format-security \
         -Wno-stringop-truncation -Wno-unused-function -Wno-builtin-declaration-mismatch \
         -Werror=pointer-to-int-cast -Werror=int-to-pointer-cast \
         -DAMIBACKUP_HOST=1 -DAMIBACKUP_HOST_GUI=1 -I gui -I gui/inc -I ../src $(SDL_CFLAGS)
vpath %.c ../src gui .

$(STRINGS_H): ../catalogs/AmiBackup.cd ../support/gencat.py
	python3 ../support/gencat.py header ../catalogs/AmiBackup.cd $(STRINGS_H)

gui: amibackup-gui
amibackup-gui: $(GOBJS)
	gcc -o $@ $(GOBJS) $(SDL_LIBS)
$(GOBJ)/%.o: %.c $(GHDRS) | $(GOBJ)
	@echo "  CC $<"; gcc $(GFLAGS) -c -o $@ $<
$(GOBJ):
	mkdir -p $(GOBJ)

clean:
	rm -f amibackup amibackup-gui
	rm -rf $(GOBJ)

.PHONY: all gui clean
