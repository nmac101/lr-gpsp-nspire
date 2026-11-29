#include "common.h"
#include "main.h"
#include "video.h"
#include "nspire.h"
#include "nspire_frontend.h"

#include <string.h>

/* Canonical globals used by the standalone host and other core modules. */
u16 *gba_screen_pixels = NULL;
s32 affine_reference_x[2];
s32 affine_reference_y[2];

/* New libretro video.cc renderer symbols (renamed at compile time). */
extern void video_cc_update_scanline(void);
extern void video_cc_video_reload_counters(void);
extern u16 *video_cc_gba_screen_pixels;
extern s32 video_cc_affine_reference_x[2];
extern s32 video_cc_affine_reference_y[2];

/* Legacy C renderer symbols from old_video/video.c (renamed at compile time). */
extern void old_video_update_scanline(void);
extern void old_video_video_reload_counters(void);
extern u16 *old_video_gba_screen_pixels;
extern s32 old_video_affine_reference_x[2];
extern s32 old_video_affine_reference_y[2];

static void sync_state_to_renderer(int use_old_renderer)
{
  if (use_old_renderer) {
    old_video_gba_screen_pixels = gba_screen_pixels;
    old_video_affine_reference_x[0] = affine_reference_x[0];
    old_video_affine_reference_x[1] = affine_reference_x[1];
    old_video_affine_reference_y[0] = affine_reference_y[0];
    old_video_affine_reference_y[1] = affine_reference_y[1];
  } else {
    video_cc_gba_screen_pixels = gba_screen_pixels;
    video_cc_affine_reference_x[0] = affine_reference_x[0];
    video_cc_affine_reference_x[1] = affine_reference_x[1];
    video_cc_affine_reference_y[0] = affine_reference_y[0];
    video_cc_affine_reference_y[1] = affine_reference_y[1];
  }
}

static void sync_state_from_renderer(int use_old_renderer)
{
  if (use_old_renderer) {
    affine_reference_x[0] = old_video_affine_reference_x[0];
    affine_reference_x[1] = old_video_affine_reference_x[1];
    affine_reference_y[0] = old_video_affine_reference_y[0];
    affine_reference_y[1] = old_video_affine_reference_y[1];
  } else {
    affine_reference_x[0] = video_cc_affine_reference_x[0];
    affine_reference_x[1] = video_cc_affine_reference_x[1];
    affine_reference_y[0] = video_cc_affine_reference_y[0];
    affine_reference_y[1] = video_cc_affine_reference_y[1];
  }
}

/* Drawing a frame in one go.
 *
 * gpSP drew each scanline when the game's CPU reached it: 160 times a frame
 * the renderer's code and data pushed the game's out of the CPU's small
 * caches, and the other way round (on a CX at 189 MHz, Kirby: 11.4 ms a
 * frame for the game's code when frames are drawn, 7.8 when they aren't).
 * Now a line's display registers are kept when the CPU reaches it, and all
 * the lines are drawn at the last one. A line has to look as it would have:
 * before the game changes anything else lines are drawn from (video memory,
 * the affine reference points, the video mode: arm_stub.S and gba_memory.c
 * call nspire_video_flush), the lines that wait are drawn.
 *
 * Lines whose registers are the same share one copy ("run"): most frames
 * have one or two. */
u32 nspire_defer_drawing = 1;

#define KEPT_REGS  0x58   /* bytes: DISPCNT to BLDY */
#define KEPT_WORDS (KEPT_REGS / 4)

static struct
{
  u32 first_line;
  u32 regs[KEPT_WORDS];
} runs[160];
static u32 run_count;
static u32 pending_start, pending_end;   /* lines pending_start..pending_end - 1 wait */

/* Word 1 is DISPSTAT and VCOUNT: they change every line, and the renderers
 * only read VCOUNT, which is set for each line as it's drawn. */
typedef u32 __attribute__((may_alias)) u32_alias;
static int same_regs(const u32 *a, const u32_alias *b)
{
  u32 i, differ = a[0] ^ b[0];
  for (i = 2; i < KEPT_WORDS; i++)
    differ |= a[i] ^ b[i];
  return !differ;
}

static void draw_line(int use_old_renderer)
{
  if (use_old_renderer)
    old_video_update_scanline();
  else
    video_cc_update_scanline();
}

void nspire_video_discard(void)
{
  pending_start = pending_end = 0;
  run_count = 0;
  reg[VIDEO_PENDING] = 0;
}

void nspire_video_flush(void)
{
  int use_old_renderer = (nspire_video_renderer_choice != 0);
  u32 now[KEPT_WORDS];
  u32 line, run = 0, start = 0;

  if (pending_start == pending_end)
  {
    reg[VIDEO_PENDING] = 0;
    return;
  }
  if (nspire_perf_on)
    start = nspire_ticks();

  memcpy(now, io_registers, KEPT_REGS);
  sync_state_to_renderer(use_old_renderer);
  for (line = pending_start; line < pending_end; line++)
  {
    while (run + 1 < run_count && runs[run + 1].first_line <= line)
      run++;
    if (line == pending_start || runs[run].first_line == line)
      memcpy(io_registers, runs[run].regs, KEPT_REGS);
    write_ioreg(REG_VCOUNT, line);
    draw_line(use_old_renderer);
  }
  sync_state_from_renderer(use_old_renderer);
  memcpy(io_registers, now, KEPT_REGS);

  pending_start = pending_end;
  run_count = 0;
  reg[VIDEO_PENDING] = 0;
  if (nspire_perf_on)
    nspire_render_ticks += nspire_ticks() - start;
}

void update_scanline(void)
{
  int use_old_renderer = (nspire_video_renderer_choice != 0);
  u32 line = read_ioreg(REG_VCOUNT);
  u32 start = 0;

  if (nspire_defer_drawing && line < 160)
  {
    if (skip_next_frame)
      return;
    /* A line out of turn (a new frame, a state loaded): start again. */
    if (line != pending_end)
    {
      nspire_video_flush();
      pending_start = pending_end = line;
    }
    /* Compared where they are: most lines are the same as the one before. */
    if (!run_count || !same_regs(runs[run_count - 1].regs, (const u32_alias *)io_registers))
    {
      runs[run_count].first_line = line;
      memcpy(runs[run_count].regs, io_registers, KEPT_REGS);
      run_count++;
    }
    pending_end = line + 1;
    reg[VIDEO_PENDING] = (u32)-4;
    if (line == 159)
      nspire_video_flush();
    return;
  }

  /* Drawing time, for the detailed FPS counter and the speed test. The
   * timer's 30 us steps are coarse for a line, but even out over a frame. */
  if (nspire_perf_on && !skip_next_frame)
    start = nspire_ticks();
  sync_state_to_renderer(use_old_renderer);
  draw_line(use_old_renderer);
  sync_state_from_renderer(use_old_renderer);
  if (nspire_perf_on && !skip_next_frame)
    nspire_render_ticks += nspire_ticks() - start;
}

void video_reload_counters(void)
{
  int use_old_renderer = (nspire_video_renderer_choice != 0);
  nspire_video_flush();
  sync_state_to_renderer(use_old_renderer);
  if (use_old_renderer)
    old_video_video_reload_counters();
  else
    video_cc_video_reload_counters();
  sync_state_from_renderer(use_old_renderer);
}
