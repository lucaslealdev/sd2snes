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

   snesamp.c: music player for the SNESAMP ROM (Mk.III and Pro only)

   The MCU decodes the file and sends the samples to the FIFO of the snesamp
   core (4096 stereo frames), which plays them at the file's sample rate. The
   ROM controls it through the MSU-1 registers, so the loop here takes the
   place of msu1_loop().
*/

#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "config.h"
#include "uart.h"
#include "ff.h"
#include "fileops.h"
#include "fpga.h"
#include "fpga_spi.h"
#include "cli.h"
#include "hwinfo.h"
#include "memory.h"
#include "msu1.h"
#include "smc.h"
#include "snes.h"
#include "sort.h"
#include "timer.h"
#include "usb.h"
#include "usbhw.h"
#include "mad/mp3.h"
#include "snesamp.h"
#include "snesamp_bars.h"

/* CPU cycle counter */
#define DEMCR                   (*(volatile uint32_t*)0xE000EDFC)
#define DEMCR_TRCENA            (1UL << 24)
#define DWT_CTRL                (*(volatile uint32_t*)0xE0001000)
#define DWT_CYCCNT              (*(volatile uint32_t*)0xE0001004)

/* reads below a sector go through the file's sector buffer, so any address
   will do for them */
#define READ_CHUNK              (256)

#define FRAMES_PER_BLOCK        (32)      /* of the decoder */
#define FRAMES_PER_FILL         (1152)    /* less than half the FIFO */

/* Spectra wait here until their samples are played. They are more than the FIFO
   holds. */
#define FRAMES_PER_BARS         (576)     /* half a FRAMES_PER_FILL */
#define BARS_COUNT              (8)

#define END_LEVEL               (256)     /* at least 5 ms */

#define LIST_TIMEOUT_MS         (3000)    /* to read titles and lengths */

#define STACK_PATTERN           (0xa5a5a5a5UL)

extern FIL msuaudio;
extern DWORD pcm_cltbl[CLTBL_SIZE];
extern uint32_t __heap_start[], __stack[];

/* 48 samples of a sine, -12 dBFS: 1 kHz at 48 kHz */
static const int16_t tone[13] = {
  0, 1069, 2120, 3135, 4096, 4987, 5793, 6499, 7094, 7568, 7913, 8122, 8192
};

/* The decoder's memory. mp3_work_t comes first, see sort.h. */
#define mp3_work                (*(mp3_work_t*)ptrcache)
#define mp3                     (*(mp3_t*)((mp3_work_t*)ptrcache + 1))
/* the same memory for files that don't need the decoder */
#define fft                     (*(bars_fft_t*)ptrcache)
_Static_assert(sizeof(ptrcache) >= sizeof(bars_fft_t), "ptrcache is too small");

static struct {
  uint8_t type;                 /* enum snesamp_type */
  uint8_t channels;
  uint8_t opening;              /* the SNES waits for the track */
  uint8_t at_end;               /* of the file: repeat it or finish? */
  uint8_t eof;                  /* all samples are in the FIFO */
  uint8_t ended;                /* and played */
  uint8_t error;
  uint8_t playing;
  uint8_t repeat;
  uint8_t got_samples;          /* since the start or the last repeat */
  uint8_t first_block;          /* of a fill */
  uint8_t skip;                 /* blocks not to play after a seek */
  uint8_t count;                /* number of tracks */
  uint16_t track;
  uint16_t second;              /* it was asked to start with */
  uint32_t rate;
  uint32_t data_start;          /* of the music in the file */
  uint32_t data_end;
  uint32_t data_pos;            /* WAV and PCM */
  uint32_t loop_pos;
  uint32_t sent;                /* frames sent to the FIFO */
  /* The track's position is played - base + start. After a repeat the FIFO
     still has the end of the last round. */
  uint32_t base, start;
  uint32_t next_base, next_start;
  uint16_t underruns;           /* of the tracks before */
  uint16_t dropped;
  uint32_t seconds;             /* of the tracks before */
  uint32_t busy;                /* cycles */
} amp;

static uint8_t bars[BARS_COUNT][SNESAMP_BARS_SIZE];
static snesamp_live_t live;
static snesamp_diag_t diag;

/* The stack may use all RAM behind the variables. Fill what it doesn't use now
   to see later how far down it went. */
static void stack_paint(void) {
  uint32_t *p = __heap_start;
  uint32_t *end = (uint32_t*)__get_MSP() - 16;
  while(p < end) *p++ = STACK_PATTERN;
}

static uint16_t stack_unused(void) {
  uint32_t *p = __heap_start;
  while(p < __stack && *p == STACK_PATTERN) p++;
  return 4 * (p - __heap_start);
}

/* ---- file ---- */

static unsigned int io_read(void *ctx, void *buf, unsigned int len) {
  uint8_t *p = buf;
  unsigned int total = 0;
  uint32_t time;
  UINT chunk, count;

  while(len) {
    chunk = len < READ_CHUNK ? len : READ_CHUNK;
    time = DWT_CYCCNT;
    if(f_read(&msuaudio, p, chunk, &count) != FR_OK) {
      diag.read_errors++;
      break;
    }
    time = (DWT_CYCCNT - time) / (CONFIG_CPU_FREQUENCY / 10000);
    if(time > diag.read_max) diag.read_max = time;
    total += count;
    p += count;
    len -= count;
    if(count < chunk) break;
  }
  return total;
}

static int io_seek(void *ctx, uint32_t pos) {
  return f_lseek(&msuaudio, pos) != FR_OK;
}

/* ---- samples ---- */

static void set_rate(uint32_t rate) {
  if(amp.rate != rate) {
    amp.rate = rate;
    pcm_set_rate(rate);
  }
}

static uint8_t *get_bars(uint32_t frame) {
  return bars[frame / FRAMES_PER_BARS % BARS_COUNT];
}

static void output(int16_t const *samples, unsigned int frames) {
  pcm_write(samples, frames);
  amp.sent += frames;
  amp.got_samples = 1;
}

static void io_output(void *ctx, int16_t const samples[2 * FRAMES_PER_BLOCK]) {
  pcm_status_t status;

  if(amp.first_block) {
    /* the FIFO is at its lowest here: the time before this went into the
       wait, the file and the first granule */
    amp.first_block = 0;
    set_rate(mp3.header.samplerate);
    if(amp.playing && !amp.opening) {
      pcm_get_status(&status);
      if(status.level < diag.level_min) diag.level_min = status.level;
    }
  }
  if(amp.skip) {
    amp.skip--;
    return;
  }
  output(samples, FRAMES_PER_BLOCK);
}

static void io_lines(void *ctx, mad_fixed_t const xr[2][576]) {
  bars_lines(get_bars(amp.sent), xr, mp3.header.channels, mp3.header.samplerate);
}

static const mp3_io_t mp3_io = { NULL, io_read, io_seek, io_output, io_lines };

static void mp3_start(void) {
  io_seek(NULL, 0);
  mp3_init(&mp3, &mp3_work, &mp3_io, 0);
}

/* The end of the file. The SNES may turn repeat on or off until the FIFO is
   almost empty; a short file ends before it has the chance. */
static void at_end(void) {
  static const int16_t silence[2 * FRAMES_PER_BLOCK];
  pcm_status_t status;

  /* a start behind the last sample is no error */
  if(amp.start && !amp.sent) output(silence, FRAMES_PER_BLOCK);
  if(amp.repeat && amp.got_samples) {
    amp.at_end = 0;
    amp.got_samples = 0;
    amp.skip = 0;
    amp.base = amp.next_base;
    amp.start = amp.next_start;
    amp.next_base = amp.sent;
    if(amp.type == SNESAMP_MP3) {
      amp.next_start = 0;
      mp3_start();
    } else {
      amp.next_start = (amp.loop_pos - amp.data_start) / (2 * amp.channels);
      amp.data_pos = amp.loop_pos;
      io_seek(NULL, amp.data_pos);
    }
    return;
  }
  if(amp.got_samples) {
    pcm_get_status(&status);
    if(!amp.playing || status.level > END_LEVEL) return;
  }
  /* the last 32 frames of the FIFO wait in the core's filter for more */
  pcm_write(silence, FRAMES_PER_BLOCK);
  amp.eof = 1;
}

static void fill_mp3(void) {
  amp.first_block = 1;
  switch(mp3_decode_frame(&mp3)) {
    case MP3_SKIPPED:
      /* after a seek the first ones may need data from before it */
      if(amp.got_samples) diag.skipped++;
      break;
    case MP3_EOF:
      amp.at_end = 1;
      break;
    default:
      break;
  }
}

/* 16 bit samples, little endian like the MCU and the FIFO */
static void fill_samples(void) {
  int16_t *buf = (int16_t*)file_buf;
  unsigned int framesize = 2 * amp.channels;
  unsigned int left = FRAMES_PER_FILL;
  unsigned int frames, count, i, n, filled = 0;
  uint8_t *new_bars = get_bars(amp.sent);
  pcm_status_t status;

  if(amp.playing && !amp.opening) {
    pcm_get_status(&status);
    if(status.level < diag.level_min) diag.level_min = status.level;
  }
  memset(fft.re, 0, sizeof(fft.re));
  while(left && !amp.at_end) {
    frames = sizeof(file_buf) / 4;
    if(frames > left) frames = left;
    count = frames * framesize;
    if(count > amp.data_end - amp.data_pos) count = amp.data_end - amp.data_pos;
    count = io_read(NULL, buf, count);
    amp.data_pos += count;
    i = count / framesize;
    if(i) {
      if(amp.channels == 1) {
        for(n = i; n--; ) buf[2 * n] = buf[2 * n + 1] = buf[n];
      }
      output(buf, i);
      for(n = 0; n < i && filled < BARS_FFT; n++) {
        fft.re[filled++] = (buf[2 * n] + buf[2 * n + 1]) >> 1;
      }
    }
    if(i < frames) amp.at_end = 1;
    left -= frames;
  }
  bars_samples(new_bars, &fft, amp.rate);
  memcpy(get_bars(amp.sent - 1), new_bars, SNESAMP_BARS_SIZE);
}

/* One second on the left, one on the right, one on both */
static void fill_tone(void) {
  int16_t buf[2 * 48];

  for(unsigned int left = FRAMES_PER_FILL; left >= 48; left -= 48) {
    unsigned int part = (amp.sent / 48000) % 3;
    for(unsigned int i = 0; i < 48; i++) {
      unsigned int n = i % 24;
      int16_t sample = tone[n > 12 ? 24 - n : n];
      if(i >= 24) sample = -sample;
      buf[2 * i] = part == 1 ? 0 : sample;
      buf[2 * i + 1] = part == 0 ? 0 : sample;
    }
    output(buf, 48);
  }
}

static void fill(void) {
  switch(amp.type) {
    case SNESAMP_MP3:
      fill_mp3();
      break;
    case SNESAMP_WAV:
    case SNESAMP_PCM:
      fill_samples();
      break;
    case SNESAMP_TONE:
      fill_tone();
      break;
  }
}

/* ---- tracks ---- */

static uint32_t get_le32(uint8_t const *p) {
  return p[0] | (p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* 16 bit PCM, mono or stereo */
static int open_wav(void) {
  uint8_t buf[40];
  uint32_t pos = 12, size;
  uint8_t have_format = 0;

  if(io_read(NULL, buf, 12) < 12 || memcmp(buf, "RIFF", 4)
     || memcmp(buf + 8, "WAVE", 4)) return 0;
  for(;;) {
    if(io_seek(NULL, pos) || io_read(NULL, buf, 8) < 8) return 0;
    size = get_le32(buf + 4);
    pos += 8;
    if(!memcmp(buf, "data", 4)) break;
    if(!memcmp(buf, "fmt ", 4)) {
      unsigned int len = size < sizeof(buf) ? size : sizeof(buf);
      uint16_t format;
      uint32_t rate;
      if(len < 16 || io_read(NULL, buf, len) < len) return 0;
      format = buf[0] | (buf[1] << 8);
      /* WAVE_FORMAT_EXTENSIBLE has the real one further on */
      if(format == 0xfffe && len >= 26) format = buf[24] | (buf[25] << 8);
      amp.channels = buf[2];
      rate = get_le32(buf + 4);
      if(format != 1 || buf[3] || amp.channels < 1 || amp.channels > 2
         || buf[14] != 16 || buf[15] || rate < 8000 || rate > 48000) return 0;
      set_rate(rate);
      have_format = 1;
    }
    size += size & 1;
    /* also ends the loop for a damaged size */
    if(size > msuaudio.fsize - pos) return 0;
    pos += size;
  }
  if(!have_format) return 0;
  amp.data_start = amp.data_pos = amp.loop_pos = pos;
  /* files made by streaming have no valid size */
  if(size > msuaudio.fsize - pos) size = msuaudio.fsize - pos;
  amp.data_end = pos + size;
  return io_seek(NULL, pos) == 0;
}

static int open_pcm(void) {
  uint8_t buf[8];
  uint32_t loop;

  if(io_read(NULL, buf, 8) < 8 || memcmp(buf, "MSU1", 4)) return 0;
  amp.channels = 2;
  amp.data_start = amp.data_pos = amp.loop_pos = MSU_PCM_OFFSET_WAVEDATA;
  amp.data_end = msuaudio.fsize;
  loop = get_le32(buf + 4);
  if(loop < (amp.data_end - amp.data_start) / 4) amp.loop_pos += loop * 4;
  set_rate(44100);
  return 1;
}

static uint8_t get_type(const char *name) {
  const char *ext = strrchr(name, '.');
  if(!ext) return SNESAMP_NONE;
  if(!strcasecmp(ext, ".mp3")) return SNESAMP_MP3;
  if(!strcasecmp(ext, ".wav")) return SNESAMP_WAV;
  if(!strcasecmp(ext, ".pcm")) return SNESAMP_PCM;
  return SNESAMP_NONE;
}

/* Leaves the name in file_buf */
static int open_file(uint16_t track) {
  char *name = (char*)file_buf;
  uint32_t record;

  if(track >= amp.count) return 0;
  record = sram_readlong(SNESAMP_INDEX_ADDR + 4L * track);
  sram_readstrn(name, record + 8, 256);
  printf("snesamp: %s\n", name);
  amp.type = get_type(name);
  if(f_open_clust(&msuaudio, sram_readlong(record), sram_readlong(record + 4))
     != FR_OK) return 0;
  /* for quick seeks; a file with too many fragments goes without */
  msuaudio.cltbl = pcm_cltbl;
  pcm_cltbl[0] = CLTBL_SIZE;
  if(f_lseek(&msuaudio, CREATE_LINKMAP) != FR_OK) msuaudio.cltbl = NULL;
  switch(amp.type) {
    case SNESAMP_MP3:
      mp3_start();
      amp.data_start = mp3.pos;
      amp.data_end = msuaudio.fsize;
      return 1;
    case SNESAMP_WAV:
      return open_wav();
    case SNESAMP_PCM:
      return open_pcm();
  }
  return 0;
}

/* Silence the DAC and empty the FIFO */
static void stop(void) {
  pcm_status_t status;
  tick_t timeout = getticks() + MS_TO_TICKS(50);

  /* it turns the volume down before it stops */
  dac_pause();
  do {
    pcm_get_status(&status);
  } while(!status.silent && !time_after(getticks(), timeout));
  if(!amp.eof) amp.underruns += status.underruns;
  amp.dropped += status.dropped;
  if(amp.rate) amp.seconds += status.played / amp.rate;
  dac_reset(0);
  f_close(&msuaudio);
  amp.type = SNESAMP_NONE;
  amp.playing = 0;
  amp.repeat = 0;
  amp.at_end = 0;
  amp.eof = 0;
  amp.ended = 0;
  amp.opening = 0;
  amp.error = 0;
  amp.rate = 0;
  amp.sent = 0;
  amp.got_samples = 0;
  amp.skip = 0;
  amp.base = amp.start = amp.next_base = amp.next_start = 0;
  memset(bars, 0, sizeof(bars));
  diag.cpu_max = 0;
  diag.level_min = 0xffff;
  diag.skipped = 0;
  diag.read_max = 0;
}

static uint32_t position(uint32_t played) {
  if(played >= amp.next_base) return played - amp.next_base + amp.next_start;
  return played - amp.base + amp.start;
}

/* Go to amp.second in the file that was just opened. bytes and frames say how
   far it was before, if it's the same file. */
static void seek_second(uint32_t bytes, uint32_t frames) {
  uint32_t start, framesize = 2 * amp.channels;

  if(amp.type == SNESAMP_MP3) {
    mp3_seek_second(&mp3, msuaudio.fsize, amp.second, bytes, frames);
    if(!mp3.ref) return;        /* no music in it */
    set_rate(mp3.header.samplerate);
    /* the first granule lacks its other half, and the filter remembers it */
    amp.skip = 2 * 576 / FRAMES_PER_BLOCK;
  }
  start = amp.second * amp.rate;
  amp.start = amp.next_start = start;
  if(amp.type != SNESAMP_MP3) {
    if(start > (amp.data_end - amp.data_start) / framesize) {
      amp.data_pos = amp.data_end;
    } else {
      amp.data_pos = amp.data_start + start * framesize;
    }
    io_seek(NULL, amp.data_pos);
  }
}

static void open_track(uint16_t track, uint16_t second) {
  uint32_t bytes = 0, frames = 0;

  if(track == amp.track && amp.type == SNESAMP_MP3) {
    bytes = mp3.pos - amp.data_start;
    frames = position(amp.sent);
  }
  stop();
  amp.track = track;
  amp.second = second;
  amp.opening = 1;
  set_msu_status(MSU_SNES_STATUS_CLEAR_AUDIO_PLAY
                 | MSU_SNES_STATUS_CLEAR_AUDIO_REPEAT
                 | MSU_SNES_STATUS_CLEAR_AUDIO_ERROR);
  if(track == SNESAMP_TRACK_TONE) {
    amp.type = SNESAMP_TONE;
    set_rate(48000);
  } else if(!open_file(track)) {
    amp.type = SNESAMP_NONE;
    amp.eof = 1;
  } else {
    if(second) seek_second(bytes, frames);
    if(amp.type != SNESAMP_MP3) bars_init(&fft);
  }
}

/* Tell the SNES when there is something to play, or that there isn't */
static void check_opened(void) {
  /* the SNES may have changed its mind while this one was decoded */
  if(get_msu_track() != amp.track || (uint16_t)get_msu_offset() != amp.second) {
    return;
  }
  if(amp.got_samples) {
    amp.opening = 0;
    set_msu_status(MSU_SNES_STATUS_CLEAR_AUDIO_BUSY);
  } else if(amp.eof) {
    printf("snesamp: can't play track %d\n", amp.track);
    amp.opening = 0;
    amp.error = 1;
    amp.ended = 1;
    set_msu_status(MSU_SNES_STATUS_CLEAR_AUDIO_BUSY
                   | MSU_SNES_STATUS_SET_AUDIO_ERROR);
  }
}

static void control(uint16_t status) {
  /* the flags are in status already */
  set_msu_status(MSU_INT_STATUS_CLEAR_CTRL_PENDING);
  amp.repeat = !!(status & MSU_FPGA_STATUS_CTRL_REPEAT_FLAG_BIT);
  amp.playing = !!(status & MSU_FPGA_STATUS_CTRL_PLAY_FLAG_BIT) && !amp.ended;
  set_msu_status(
    (amp.repeat ? MSU_SNES_STATUS_SET_AUDIO_REPEAT
                : MSU_SNES_STATUS_CLEAR_AUDIO_REPEAT)
    | (amp.playing ? MSU_SNES_STATUS_SET_AUDIO_PLAY
                   : MSU_SNES_STATUS_CLEAR_AUDIO_PLAY));
  if(amp.playing) dac_play(); else dac_pause();
}

static void check_ended(void) {
  pcm_status_t status;

  pcm_get_status(&status);
  if(!status.level) {
    dac_pause();
    amp.ended = 1;
    amp.playing = 0;
    set_msu_status(MSU_SNES_STATUS_CLEAR_AUDIO_PLAY);
  }
}

/* ---- what the ROM shows ---- */

static void update_live(void) {
  pcm_status_t status;
  uint32_t pos = 0, size = 0;

  pcm_get_status(&status);
  live.seconds = amp.rate ? position(status.played) / amp.rate : 0;
  if(amp.type != SNESAMP_NONE && amp.type != SNESAMP_TONE) {
    pos = (amp.type == SNESAMP_MP3 ? mp3.pos : amp.data_pos) - amp.data_start;
    size = amp.data_end - amp.data_start;
  }
  memcpy(live.spectrum, get_bars(status.played), sizeof(live.spectrum));
  /* files may be larger than 2^32 / 225 */
  size = size / 225 + 1;
  live.bar = pos / size < 225 ? pos / size : 225;
  live.seq++;
  sram_writeblock((uint8_t*)&live + 1, SNESAMP_LIVE_ADDR + 1, sizeof(live) - 1);
  sram_writebyte(live.seq, SNESAMP_LIVE_ADDR);
}

static void update_diag(uint32_t cycles) {
  pcm_status_t status;

  pcm_get_status(&status);
  diag.state = amp.error ? SNESAMP_ERROR
             : amp.ended ? SNESAMP_ENDED
             : amp.playing ? SNESAMP_PLAYING
             : amp.opening ? SNESAMP_OPENING
             : amp.type ? SNESAMP_READY
             : SNESAMP_STOPPED;
  diag.type = amp.type;
  diag.track = amp.track;
  diag.rate = amp.rate;
  diag.kbps = amp.type == SNESAMP_MP3 ? mp3.header.bitrate / 1000
            : amp.type == SNESAMP_NONE ? 0
            : amp.rate * 32 / 1000;
  diag.cpu = amp.busy / (cycles / 100);
  amp.busy = 0;
  if(amp.playing && diag.cpu > diag.cpu_max) diag.cpu_max = diag.cpu;
  /* running dry at the end of a track is right */
  if(!amp.eof) diag.underruns = amp.underruns + status.underruns;
  diag.dropped = amp.dropped + status.dropped;
  diag.played = amp.seconds + (amp.rate ? status.played / amp.rate : 0);
  diag.stack_free = stack_unused();
  sram_writeblock(&diag, SNESAMP_DIAG_ADDR, sizeof(diag));
}

/* ---- interface ---- */

uint8_t snesamp_check_rom(snes_romprops_t *props, uint32_t file_offset) {
  uint8_t header[5];
  FILINFO fno;

  if(props->mapper_id != 0 || props->offset != 0
     || file_handle.fsize != SNESAMP_ROM_SIZE) return 0;
  if(file_readblock(header, file_offset + SNESAMP_HEADER_ADDR, sizeof(header))
     < sizeof(header) || memcmp(header, "SAMP", 4)
     || header[4] != SNESAMP_VERSION) return 0;
  fno.lfname = NULL;
  fno.lfsize = 0;
  return f_stat((const TCHAR*)FPGA_SNESAMP, &fno) == FR_OK;
}

/* ---- the list ---- */

/* The request waits behind the part of ptrcache that is used for sorting.
   Nothing else uses it while a ROM is loaded. */
#define REQUEST_MAGIC           (0x504d4153UL)
#define request                 (*(request_t*)(ptrcache + QSORT_MAXELEM))
typedef struct {
  uint32_t magic;
  char dir[256];
  char file[256];               /* to start with, or "" */
} request_t;
_Static_assert(sizeof(ptrcache) >= 4 * QSORT_MAXELEM + sizeof(request_t),
               "no room for the request in ptrcache");

/* names are compared up to here */
#define COMPARE_LEN             (128)

unsigned int snesamp_free_ram(void) {
  return 4 * (__stack - __heap_start);
}

/* The linker makes sure of the RAM, too (lpc1756.ld, stm32f401.ld) */
uint8_t snesamp_supported(void) {
  FILINFO fno;

  fno.lfname = NULL;
  fno.lfsize = 0;
  if(snesamp_free_ram() < 4096) return SNESAMP_NO_RAM;
  if(f_stat((const TCHAR*)FPGA_SNESAMP, &fno) != FR_OK) return SNESAMP_NO_CORE;
  if(f_stat((const TCHAR*)SNESAMP_ROM, &fno) != FR_OK) return SNESAMP_NO_ROM;
  return SNESAMP_OK;
}

const char *snesamp_statusname(uint8_t status) {
  switch(status) {
    case SNESAMP_NO_RAM: return "not enough";
    case SNESAMP_NO_CORE: return "no core";
    case SNESAMP_NO_ROM: return "no snesamp.bin";
  }
  return "ok";
}

/* f_readdir() gives no long name if a character in it isn't in the code page,
   only the short one. The browser shows it like that; here the rest of the long
   name is kept. */
static void get_long_name(char *name, const DIR *dir, const char *shortname) {
  const WCHAR *lfn = dir->lfn;
  unsigned int n = 0;

  if(dir->lfn_idx != 0xffff) {
    for(; *lfn && n < 254; lfn++) {
      char c = snesamp_latin1(*lfn);
      if(c) name[n++] = c;
    }
    name[n] = 0;
    if(!*lfn) return;
  }
  strcpy(name, shortname);
}

/* Find the music in a folder. Without a start, only tell if there is any; else
   put the files into cart memory and their addresses into ptrcache. Returns
   the number of files; *start becomes the address of the file named
   request.file. */
static uint16_t scan(char *dirname, uint32_t *start) {
  char *name = (char*)file_buf + 256;
  uint32_t addr = SNESAMP_FILES_ADDR;
  uint16_t count = 0;
  DIR dir;
  FILINFO fno;

  if(f_opendir(&dir, dirname) != FR_OK) return 0;
  fno.lfname = name;
  fno.lfsize = 255;
  while(count < 0xffff && f_readdir(&dir, &fno) == FR_OK && fno.fname[0]) {
    const char *shown = name;   /* in the browser */
    if(!*name) {
      shown = fno.fname;
      get_long_name(name, &dir, fno.fname);
    }
    if((fno.fattrib & (AM_DIR | AM_HID | AM_SYS)) || name[0] == '.'
       || !get_type(shown) || !get_type(name)) continue;
    count++;
    if(!start) break;
    /* more can't be sorted, only counted */
    if(count > QSORT_MAXELEM) continue;
    if(!strcmp(shown, request.file)) *start = addr;
    ptrcache[count - 1] = addr;
    sram_writelong(fno.fclust, addr);
    sram_writelong(fno.fsize, addr + 4);
    addr += 8 + sram_writestrn(name, addr + 8, 256) + 1;
  }
  f_closedir(&dir);
  return count;
}

static int is_digit(char c) {
  return c >= '0' && c <= '9';
}

/* Compare names with their numbers as numbers: "2" comes before "10" */
static int compare(const void *a, const void *b) {
  char name1[COMPARE_LEN], name2[COMPARE_LEN];
  const char *s = name1, *t = name2;
  int i, diff;

  sram_readstrn(name1, *(uint32_t*)a + 8, COMPARE_LEN);
  sram_readstrn(name2, *(uint32_t*)b + 8, COMPARE_LEN);
  do {
    if(is_digit(*s) && is_digit(*t)) {
      while(*s == '0') s++;
      while(*t == '0') t++;
      for(i = 0; is_digit(s[i]) && is_digit(t[i]); i++);
      if(is_digit(s[i])) return 1;
      if(is_digit(t[i])) return -1;
      diff = strncmp(s, t, i);
      s += i;
      t += i;
    } else {
      diff = strncasecmp(s, t, 1);
      if(!*s) break;
      s++;
      t++;
    }
  } while(!diff);
  return diff;
}

/* The track's title and length; without the file only its name */
static void describe(uint16_t track, int with_file) {
  char title[SNESAMP_TITLE_LEN];
  uint32_t seconds = 0;
  int ok = 0;

  if(with_file) {
    ok = open_file(track);
  } else {
    sram_readstrn(file_buf, sram_readlong(SNESAMP_INDEX_ADDR + 4L * track) + 8, 256);
  }
  snesamp_filename_title(title, (char*)file_buf);
  if(ok && amp.type == SNESAMP_MP3) {
    seconds = mp3_duration(&mp3, msuaudio.fsize);
    snesamp_id3_title(title, &mp3_io);
  } else if(ok) {
    seconds = (amp.data_end - amp.data_start) / (2 * amp.channels) / amp.rate;
  }
  if(with_file) f_close(&msuaudio);
  sram_writestrn(title, SNESAMP_TITLES_ADDR + (uint32_t)SNESAMP_TITLE_LEN * track,
                 SNESAMP_TITLE_LEN);
  sram_writeshort(seconds > 0xffff ? 0xffff : seconds,
                  SNESAMP_TIMES_ADDR + 2 * track);
}

void snesamp_prepare(const uint8_t *romfile) {
  char *name = (char*)file_buf;
  char *slash;
  hwinfo_t hw;
  uint32_t start = 0;
  uint16_t total, found, first = 0, i;
  tick_t timeout;

  if(request.magic == REQUEST_MAGIC && !strcmp((const char*)romfile, SNESAMP_ROM)) {
    strcpy(name, request.dir);
  } else {
    request.file[0] = 0;
    strncpy(name, (const char*)romfile, 255);
    name[255] = 0;
    slash = strrchr(name, '/');
    /* f_opendir() wants no slash at the end, except for the root folder */
    if(slash > name) *slash = 0; else strcpy(name, "/");
  }
  request.magic = 0;

  memset(&amp, 0, sizeof(amp));
  total = found = scan(name, &start);
  if(found > QSORT_MAXELEM) found = QSORT_MAXELEM;
  qsort(ptrcache, found, 4, compare);
  amp.count = found < SNESAMP_MAX_TRACKS ? found : SNESAMP_MAX_TRACKS;
  /* a longer list starts with the selected file, if it isn't at the end */
  for(i = 0; i < found && ptrcache[i] != start; i++);
  if(i == found) i = 0;
  if(i >= amp.count) {
    first = i;
    if(first > found - amp.count) first = found - amp.count;
  }
  sram_writeblock(ptrcache + first, SNESAMP_INDEX_ADDR, 4 * amp.count);
  sram_writebyte(amp.count, SNESAMP_HEADER_ADDR + 5);
  sram_writebyte(i - first, SNESAMP_HEADER_ADDR + 8);
  sram_writeshort(total - amp.count, SNESAMP_HEADER_ADDR + 9);

  /* from here on ptrcache has the decoder. A slow card shouldn't keep the
     screen black for long. */
  timeout = getticks() + MS_TO_TICKS(LIST_TIMEOUT_MS);
  for(i = 0; i < amp.count; i++) {
    describe(i, !time_after(getticks(), timeout));
  }
  printf("snesamp: %d of %d tracks\n", amp.count, total);

  i = amp.count;
  memset(&amp, 0, sizeof(amp));
  amp.count = i;
  memset(&live, 0, sizeof(live));
  memset(&diag, 0, sizeof(diag));
  get_hwinfo(&hw);
  snprintf(diag.model, sizeof(diag.model), "%s %s", hw.modelname, hw.revname);
  sram_writeblock(&live, SNESAMP_LIVE_ADDR, sizeof(live));
  sram_writeblock(&diag, SNESAMP_DIAG_ADDR, sizeof(diag));
  /* the core starts with both busy flags set */
  set_msu_status(MSU_SNES_STATUS_CLEAR_AUDIO_BUSY
                 | MSU_SNES_STATUS_CLEAR_DATA_BUSY
                 | MSU_SNES_STATUS_CLEAR_AUDIO_PLAY
                 | MSU_SNES_STATUS_CLEAR_AUDIO_REPEAT
                 | MSU_SNES_STATUS_CLEAR_AUDIO_ERROR
                 | MSU_INT_STATUS_CLEAR_CTRL_PENDING);
}

uint8_t snesamp_request(void) {
  uint8_t status = snesamp_supported();
  uint32_t entry = snescmd_readlong(SNESCMD_MCU_PARAM + 4);
  char *dot;

  if(status != SNESAMP_OK) return status;
  snes_get_filepath((uint8_t*)request.dir, sizeof(request.dir));
  request.file[0] = 0;
  if(entry) {
    /* see scan_dir(); a hidden extension has a 1 for the dot */
    sram_readstrn(request.file, SRAM_MENU_ADDR + entry + 6, sizeof(request.file));
    if((dot = strchr(request.file, 1))) *dot = '.';
  } else if(!scan(request.dir, NULL)) {
    return SNESAMP_NO_MUSIC;
  }
  request.magic = REQUEST_MAGIC;
  return SNESAMP_OK;
}

/* The SNES starts over, so stop and forget what it asked for */
static void restart_snes(void) {
  stop();
  snes_reset(1);
  delay_ms(1);
  set_msu_status(MSU_SNES_STATUS_CLEAR_AUDIO_BUSY
                 | MSU_SNES_STATUS_CLEAR_DATA_BUSY
                 | MSU_SNES_STATUS_CLEAR_AUDIO_PLAY
                 | MSU_SNES_STATUS_CLEAR_AUDIO_REPEAT
                 | MSU_SNES_STATUS_CLEAR_AUDIO_ERROR
                 | MSU_INT_STATUS_CLEAR_CTRL_PENDING);
  /* answer the reset hook's check here, see save_during_msu_shortreset() */
  snes_set_mcu_cmd(0);
  snes_reset(0);
  delay_us(SNES_RELEASE_RESET_DELAY_US);
  if(!get_snes_reset()) snes_reset_loop();
}

int snesamp_loop(void) {
  uint8_t reset = SNES_RESET_NONE;
  uint16_t status;
  uint32_t start, diag_start;
  tick_t live_ticks;

  /* USB commands would keep the card and the CPU from the music */
  USB_DisableIRQ();
  USB_Connect(0);
  USB_EnableIRQ();

  DEMCR |= DEMCR_TRCENA;
  DWT_CTRL |= 1;
  stack_paint();
  stop();
  live_ticks = getticks();
  diag_start = DWT_CYCCNT;

  while(reset == SNES_RESET_NONE && fpga_test() == FPGA_TEST_TOKEN) {
    cli_entrycheck();
    reset = get_snes_reset_state();
    switch(snes_get_mcu_cmd()) {
      case 0:
        break;
      case SNES_CMD_RESET_TO_MENU:
        reset = SNES_RESET_LONG;
        break;
      case SNES_CMD_RESET:
      case SNES_CMD_RESET_LOOP_FAIL:
        reset = SNES_RESET_SHORT;
        break;
      default:
        snes_set_mcu_cmd(0);
        break;
    }
    if(reset != SNES_RESET_NONE) break;

    status = fpga_status();
    if(status & MSU_FPGA_STATUS_DATA_START) {
      set_msu_status(MSU_SNES_STATUS_CLEAR_DATA_BUSY);
    }
    if(status & MSU_FPGA_STATUS_AUDIO_START) {
      /* the flag stays until the track is open; the SNES may change its mind */
      uint16_t track = get_msu_track();
      uint16_t second = get_msu_offset();
      if(!amp.opening || track != amp.track || second != amp.second) {
        open_track(track, second);
      }
    } else if(status & MSU_FPGA_STATUS_CTRL_START) {
      control(status);
    }

    if(amp.at_end && !amp.eof) {
      at_end();
    } else if(amp.type && !amp.eof) {
      if(status & MSU_FPGA_STATUS_DAC_READ_MSB) {
        start = DWT_CYCCNT;
        fill();
        amp.busy += DWT_CYCCNT - start;
      }
    } else if(amp.eof && amp.playing) {
      check_ended();
    }
    if(amp.opening) check_opened();

    if(getticks() - live_ticks >= 3) {
      live_ticks = getticks();
      update_live();
    }
    if(DWT_CYCCNT - diag_start >= CONFIG_CPU_FREQUENCY) {
      start = DWT_CYCCNT;
      update_diag(start - diag_start);
      diag_start = start;
    }
  }

  if(reset == SNES_RESET_SHORT) {
    restart_snes();
  } else {
    reset = SNES_RESET_LONG;
    stop();
  }
  USB_DisableIRQ();
  USB_Connect(1);
  USB_EnableIRQ();
  return reset == SNES_RESET_LONG;
}
