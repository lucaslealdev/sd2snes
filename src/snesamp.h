/* sd2snes - SD card based universal cartridge for the SNES

   This program is free software; you can redistribute it and/or modify
   it under the terms of the GNU General Public License as published by
   the Free Software Foundation; version 2 of the License only.

   This program is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
   GNU General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with this program; if not, write to the Free Software
   Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA

   snesamp.h: music player for the SNESAMP ROM (Mk.III and Pro only)
*/

#ifndef SNESAMP_H
#define SNESAMP_H

#include <stdint.h>
#include "smc.h"
#include "snesamp_tag.h"

/* The player's ROM is 64 KB HiROM. It has "SAMP" and the version of this
   interface in its header block, and finds everything the firmware writes at
   fixed addresses ($C0:xxxx on the SNES). It asks for a track through the
   MSU-1 registers. */
#define SNESAMP_ROM_SIZE        (0x10000L)
#define SNESAMP_VERSION         (2)
#define SNESAMP_TITLES_ADDR     (0x0000L) /* SNESAMP_MAX_TRACKS x SNESAMP_TITLE_LEN */
#define SNESAMP_LIVE_ADDR       (0xDF00L) /* snesamp_live_t */
#define SNESAMP_DIAG_ADDR       (0xDF10L) /* snesamp_diag_t */
#define SNESAMP_HEADER_ADDR     (0xDFF0L) /* "SAMP", version, number of tracks,
                                             2 free, first track, number of
                                             files that aren't in the list */
#define SNESAMP_TIMES_ADDR      (0xE000L) /* uint16_t seconds, 0: unknown */

#define SNESAMP_MAX_TRACKS      (99)
#define SNESAMP_TRACK_TONE      (0xffff)  /* test tone: left, right, both */

/* The firmware's own data, behind the ROM: addresses of the tracks' file
   records, and the records: start cluster, size, name */
#define SNESAMP_INDEX_ADDR      (0x010000L)
#define SNESAMP_FILES_ADDR      (0x010200L)

/* the ROM as the menu starts it; it also works as a game, with the music in
   its folder */
#define SNESAMP_ROM             "/sd2snes/snesamp.bin"

/* mcu_status_t.snesamp and SRAM_SNESAMP_STATUS. The menu only offers the
   player for SNESAMP_OK, which is no value that an older firmware leaves. */
#define SNESAMP_OK              (0xa5)
#define SNESAMP_NO_RAM          (1)
#define SNESAMP_NO_CORE         (2)
#define SNESAMP_NO_ROM          (3)
#define SNESAMP_NO_MUSIC        (4)

/* written about 30 times a second; seq changes last */
typedef struct __attribute__ ((__packed__)) {
  uint8_t seq;
  uint16_t seconds;
  uint8_t bar;                  /* position in the file, 0-225 */
  uint8_t spectrum[8];          /* 16 x 4 bits */
} snesamp_live_t;

enum snesamp_state {
  SNESAMP_STOPPED = 0,
  SNESAMP_OPENING,
  SNESAMP_READY,                /* not started yet, or paused */
  SNESAMP_PLAYING,
  SNESAMP_ENDED,
  SNESAMP_ERROR,
};

enum snesamp_type {
  SNESAMP_NONE = 0,
  SNESAMP_MP3,
  SNESAMP_WAV,
  SNESAMP_PCM,
  SNESAMP_TONE,
};

/* for the diagnostic screen, once a second */
typedef struct __attribute__ ((__packed__)) {
  uint8_t state;
  uint8_t type;
  uint16_t track;
  uint16_t rate;                /* Hz */
  uint16_t kbps;
  uint8_t cpu;                  /* percent in the last second */
  uint8_t cpu_max;              /* highest of the track */
  uint16_t level_min;           /* fewest frames in the FIFO, of the track */
  uint16_t underruns;           /* times the FIFO ran dry, since the start */
  uint16_t skipped;             /* damaged frames, of the track */
  uint16_t stack_free;          /* bytes never used while playing */
  uint16_t read_max;            /* slowest SD card read of the track, 0.1 ms */
  uint32_t played;              /* seconds of sound since the start */
  uint16_t read_errors;         /* since the start */
  uint16_t dropped;             /* frames the FIFO had no room for, always 0 */
  char model[16];
} snesamp_diag_t;

/* Is this the ROM of the player, and is its FPGA core there? The ROM's file
   must be open. */
uint8_t snesamp_check_rom(snes_romprops_t *props, uint32_t file_offset);

/* Can the player run on this cartridge, with the files on this card? */
uint8_t snesamp_supported(void);
const char *snesamp_statusname(uint8_t status);
unsigned int snesamp_free_ram(void);

/* Keep what the menu asked for (SNES_CMD_SNESAMP) for snesamp_prepare().
   Returns SNESAMP_OK or why it can't be played. */
uint8_t snesamp_request(void);

/* List the music for the ROM: what snesamp_request() got or, if the ROM was
   started like a game, the folder of romfile. The SNES must be in reset. */
void snesamp_prepare(const uint8_t *romfile);

/* Play. Returns 0 after a short reset, to be called again, and 1 to go back
   to the menu. */
int snesamp_loop(void);

#endif
