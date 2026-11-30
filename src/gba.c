/*
 * gba.c - GBA system core: init/reset, ROM load, frame loop, timing.
 * Clean-room implementation.
 */
#include "gba.h"
#include "mem.h"
#include "arm.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const uint8_t builtin_bios[BIOS_SIZE] = {0};   /* zeros OK: many titles boot */

void gba_init(GBA *g) {
    memset(g, 0, sizeof(GBA));
    g->frameskip = 0;
    g->throttle = 60;
    g->bios_enabled = true;
    g->bios_fastboot = true;
    g->save_type = 0;
    g->cpu.cpsr = 0x0000001F;   /* SVC mode, IRQ disabled */
    g->cpu.m = 0;
    g->ppu.dispcnt = 0x0000;
    g->ppu.dispstat = 0;
    g->ppu.vcount = 0;
    g->ie = 0;
    g->if_reg = 0;
    g->ime = false;
    g->key_input = 0x03FF;        /* all released (low active) */
    g->cycle = 0;
    g->frame_base = 0;
    g->frame_count = 0;
    g->n_cheats = 0;
    g->state_buf = NULL;
    g->state_size = 0;
    g->rom_mask = ROM_MAX - 1;
    /* built-ins */
    memcpy(g->bios, builtin_bios, BIOS_SIZE);
}

void gba_reset(GBA *g) {
    memset(g->ewram, 0, sizeof(g->ewram));
    memset(g->iwram, 0, sizeof(g->iwram));
    memset(g->vram, 0, sizeof(g->vram));
    memset(g->oam, 0, sizeof(g->oam));
    memset(g->pal, 0, sizeof(g->pal));
    memset(g->io, 0, sizeof(g->io));
    memset(g->io_raw, 0, sizeof(g->io_raw));
    memset(&g->timer, 0, sizeof(g->timer));
    memset(&g->dma, 0, sizeof(g->dma));
    apu_reset(g);
    memset(&g->ppu, 0, sizeof(g->ppu));
    /* GBATEK / mGBA GBAIOInit: the affine parameters reset to the identity
       matrix (PA = PD = 256). Bitmap modes 3-5 use BG2's matrix, so a game
       that never writes BG2PA/PD would otherwise render a degenerate
       (collapsed) bitmap instead of the unscaled one. */
    g->ppu.pa[0] = g->ppu.pd[0] = 256;
    g->ppu.pa[1] = g->ppu.pd[1] = 256;
    g->cycle = 0;
    g->frame_base = 0;
    g->frame_count = 0;
    g->cst.halt = false;
    g->cst.swi_stall = 0;
    g->cst.stopped = false;
    g->cst.wait_mask = 0;
    g->ime = false;
    g->if_reg = 0;
    g->ie = 0;
    g->ppu.vcount = 0;

    /* Boot. The default (BIOS fast boot) replicates the state the real BIOS
       leaves after its init and jumps straight into the cartridge, so no
       copyrighted BIOS dump is required. With fast boot disabled, a BIOS
       image present and the intro not skipped, the ARM7 starts at
       0x00000000 and runs the BIOS. */
    if (g->bios_enabled && !g->bios_fastboot && !g->skip_intros &&
        g->bios_loaded) {
        g->cpu.cpsr = 0x0000001F;        /* system mode, ARM state, IRQ enabled */
        for (int i = 0; i < 16; i++) g->cpu.r[i] = 0;
        g->cpu.r[13] = 0x03007F00;       /* SP (USR/SYS) */
        g->cpu.r[15] = 0x00000000;       /* BIOS entry */
        g->cpu.bank[BANK_IRQ][5] = 0x03007FA0;
        g->cpu.bank[BANK_SVC][5] = 0x03007FE0;
        g->cpu.bank[0][5] = 0x03007F00;
        g->io[0x130] = 0xFF; g->io[0x131] = 0x03;
        g->key_input = 0x03FF;
        return;
    }

    g->cpu.cpsr = 0x0000001F;            /* system mode, ARM state, IRQ enabled */
    for (int i = 0; i < 16; i++) g->cpu.r[i] = 0;
    g->cpu.r[13] = 0x03007F00;           /* SP (USR/SYS) */
    g->cpu.r[15] = 0x08000000;           /* entry point in ROM */
    g->cpu.bank[BANK_IRQ][5] = 0x03007FA0;
    g->cpu.bank[BANK_SVC][5] = 0x03007FE0;
    g->cpu.bank[0][5] = 0x03007F00;
    /* default I/O state the BIOS sets up */
    g->io[0x204] = 0x00; g->io[0x205] = 0x00;
    g->io[0x130] = 0xFF; g->io[0x131] = 0x03;
    g->io[0x132] = 0x00; g->io[0x133] = 0x00;
    g->key_input = 0x03FF;

    /* Pre-arming VBlank (DISPSTAT bit 3 + IE bit 0 + IME) at boot, with the
       display in forced blank. It was added for titles such as Pokemon
       Emerald that drain their display queue from the VBlank handler, but it
       is not what the hardware does: the real BIOS hands over with IME=0 and
       lets the ROM arm interrupts itself. It also breaks titles that enable
       IE before installing their IRQ handler: the first VBlank lands on a
       null callback, the CPU jumps to address 0 and the game hangs (Eragon).
       Off by default; BA_PREARM=1 restores the old behaviour. */
    if (getenv("BA_PREARM")) {
        g->ppu.dispcnt |= 0x0080;            /* forced blank */
        g->ppu.dispstat |= 0x0008;           /* VBlank IRQ enable */
        g->ie |= 0x0001;                     /* IE: VBlank */
        g->ime = true;
    }
    gba_write8(g, 0x04000300, 1);        /* POSTFLG: BIOS has run */
    /* SIOCNT: the real BIOS leaves the serial port in 32-bit multi-play mode
       with the IRQ bit set (0x6003).  Our HLE fast boot left it at zero, which
       a title that polls SIOCNT (link menus, some save routines) can see. */
    g->io[0x128] = 0x03; g->io[0x129] = 0x60;
    g->sio_cnt = 0x6003; g->sio_data = 0; g->sio_deadline = 0;
    /* Point the IRQ vector at the BIOS default handler, as the real BIOS does.
       Only meaningful when a BIOS image is mapped: with fast boot and no dump
       the BIOS region reads as zero, so an interrupt taken before the game
       installs its own handler would execute empty space. */
    if (g->bios_loaded)
        gba_write32(g, 0x03FFFFFC, 0x00000300);  /* BIOS default IRQ handler */
    else
        bios_install_stub(g);        /* HLE stub so the first IRQ is harmless */

    /* Tras el arranque real, el prefetcher de la BIOS retiene la palabra que
       sigue a la ultima instruccion ejecutada en 0x0DC (vector de reset): una
       lectura a la BIOS desde fuera devuelve [0x0E4] = E129F000. */
    g->bios_last_pc = 0xFFFFFFFFu;
    g->bios_prefetch = 0xE129F000u;

    bus_update_waitstates(g);            /* derive region timing from WAITCNT */
}

void gba_load_bios(GBA *g, const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return;
    size_t got = fread(g->bios, 1, BIOS_SIZE, f);
    if (got < BIOS_SIZE) memset(g->bios + got, 0, BIOS_SIZE - got);
    fclose(f);
    g->bios_enabled = true;
    g->bios_loaded = (got == BIOS_SIZE);
}

/* Save size implied by the backup type.  Kept in one place so `save_size`
   can never desync from `save_type` (a desync wrote/read the .sav with the
   wrong length). */
static uint32_t save_size_for(int type) {
    return type == SAVE_FLASH128 ? 0x20000 :
           type == SAVE_FLASH64  ? 0x10000 :
           type == SAVE_SRAM     ? 0x8000  :
           type == SAVE_EEPROM   ? EEPROM_SIZE : 0;
}

/* Derive the cartridge description (save type + size) from the ROM image.
   Runs on load and whenever a state is loaded, so the backup type always
   matches the ROM that is actually loaded.  Pure computation: it does not
   touch the backup devices (see gba_load_rom for their initialisation), so it
   is safe to call after restoring a state. */
void gba_recompute_cart(GBA *g) {
    g->save_type = SAVE_NONE;
    for (uint32_t i = 0; i + 12 <= g->rom_size; i++) {
        if (memcmp(g->rom + i, "FLASH1M_", 8) == 0) { g->save_type = SAVE_FLASH128; break; }
        if (memcmp(g->rom + i, "FLASH512_", 9) == 0 ||
            memcmp(g->rom + i, "FLASH", 5) == 0) { g->save_type = SAVE_FLASH64; break; }
        if (memcmp(g->rom + i, "SRAM_", 5) == 0) { g->save_type = SAVE_SRAM; break; }
        if (memcmp(g->rom + i, "EEPROM_", 7) == 0) { g->save_type = SAVE_EEPROM; break; }
    }
    g->save_size = save_size_for(g->save_type);
}

bool gba_load_rom(GBA *g, const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0 || sz > ROM_MAX) { fclose(f); return false; }
    size_t got = fread(g->rom, 1, (size_t)sz, f);
    fclose(f);
    g->rom_size = (uint32_t)got;
    g->rom_mask = 0x1FFFFFF;
    if (g->rom_size <= 0x20000) g->rom_mask = 0x1FFFF;
    else if (g->rom_size <= 0x40000) g->rom_mask = 0x3FFFF;    /* 256K */
    else if (g->rom_size <= 0x80000) g->rom_mask = 0x7FFFF;    /* 512K */
    else if (g->rom_size <= 0x100000) g->rom_mask = 0xFFFFF;   /* 1M */
    else if (g->rom_size <= 0x200000) g->rom_mask = 0x1FFFFF;  /* 2M */
    else { g->rom_mask = 0x1FFFFFF; }
    /* title */
    memcpy(g->rom_title, g->rom + 0xA0, 12);
    g->rom_title[12] = 0;
    /* ROM Info prints this verbatim: Japanese headers are Shift-JIS and the
       OSD font only has ASCII, so anything else would come out as garbage. */
    for (int i = 0; i < 12; i++) {
        unsigned char c = (unsigned char)g->rom_title[i];
        if (c < 0x20 || c > 0x7E) g->rom_title[i] = '?';
    }
    memcpy(g->rom_code, g->rom + 0xAC, 4);
    g->rom_code[4] = 0;
    for (int i = 0; i < 4; i++) {
        unsigned char c = (unsigned char)g->rom_code[i];
        if (c < 0x20 || c > 0x7E) g->rom_code[i] = '-';
    }
    /* Save type from the marker strings Nintendo's save drivers leave in
       the ROM image (VBA-M src/core/gba/gbaFlash.cpp: EEPROM_ / SRAM_ /
       FLASH1M_ / FLASH512_ / FLASH prefixes).  Note SRAM_ (not SRAM_V):
       Fire Emblem's driver leaves "SRAM_F_V", which a literal "SRAM_V"
       comparison misses, so the ROM ended up with no backup at all. */
    gba_recompute_cart(g);
    /* RTC: el driver de Nintendo deja "SIIRTC_V" en la ROM (Pokemon RSE).
       Solo esos cartuchos mapean el chip en 0x080000C4..C8. */
    g->rtc_present = false;
    for (uint32_t i = 0; i + 8 <= g->rom_size; i++)
        if (memcmp(g->rom + i, "SIIRTC_V", 8) == 0) { g->rtc_present = true; break; }
    memset(g->save_mem, 0xFF, sizeof(g->save_mem));
    g->save_dirty = false;
    eeprom_init(g);
    flash_init(g);
    rtc_init(g);
    gba_load_battery(g, path);
    return true;
}

/* Battery save file: the ROM path with a .sav suffix. */
static void sav_path(const char *rom_path, char *out, size_t n) {
    snprintf(out, n, "%s.sav", rom_path);
}

void gba_load_battery(GBA *g, const char *rom_path) {
    char p[1200];
    sav_path(rom_path, p, sizeof p);
    FILE *f = fopen(p, "rb");
    if (!f) return;
    if (g->save_type == SAVE_EEPROM) {
        size_t got = fread(g->eeprom.data, 1, sizeof(g->eeprom.data), f);
        if (got < 0x200) memset(g->eeprom.data, 0xFF, sizeof(g->eeprom.data));
    } else {
        size_t got = fread(g->save_mem, 1, g->save_size, f);
        if (got < g->save_size) memset(g->save_mem + got, 0xFF, g->save_size - got);
    }
    fclose(f);
}

bool gba_save_battery(GBA *g, const char *rom_path) {
    if (g->save_type == SAVE_NONE || !rom_path || !rom_path[0]) return false;
    char p[1200];
    sav_path(rom_path, p, sizeof p);
    FILE *f = fopen(p, "wb");
    if (!f) return false;
    if (g->save_type == SAVE_EEPROM) fwrite(g->eeprom.data, 1, sizeof(g->eeprom.data), f);
    else                            fwrite(g->save_mem, 1, g->save_size, f);
    fclose(f);
    g->save_dirty = false;
    return true;
}

void gba_set_savetype(GBA *g, int type) {
    g->save_type = type;
    g->save_size = save_size_for(type);
    flash_init(g);
}

/* update keypad values */
void gba_update_keypad(GBA *g, uint16_t keys) {
    /* `keys` ya es activo en bajo (0 = pulsado), igual que KEYINPUT:
       se guarda tal cual, sin invertir (GBATEK). */
    g->key_input = (uint16_t)(keys & 0x3FF);
    io_trigger_keypad(g, 0);
}

/* Run one video frame: step the PPU line by line, running the CPU for the
 * cycles each scanline takes, firing HBlank/VBlank/VCount interrupts. */
static void run_frame_core(GBA *g) {
    /* La linea dura 1232 ciclos (GBATEK "LCD VBlank"): 240 px visibles = 960
       ciclos, pero el flag/IRQ de HBlank y el DMA de HBlank NO se disparan al
       acabar los pixeles visibles sino 48 ciclos despues, tras la cola de
       fetch del PPU.  mGBA (VIDEO_HDRAW_LENGTH=1008 + VIDEO_HBLANK_LENGTH=224)
       y VBA-M (lcdHDrawLen()=1008) coinciden en 1008; usar 960 adelantaba
       todas las IRQ y el DMA de HBlank 48 ciclos por linea. */
    const uint32_t hdraw_cycles   = 1008;    /* 240 px + 48 de cola de fetch */
    const uint32_t hblank_cycles  = 224;     /* total 1232 por linea */
    const uint32_t line_cycles    = hdraw_cycles + hblank_cycles;
    /* La PPU marca el reloj: cada linea dura exactamente 1232 ciclos y el frame
       228*1232 = 280896.  Los limites son absolutos respecto a `base`, de modo
       que si el CPU se pasa del limite al acabar una instruccion, la linea
       siguiente arranca en el limite ideal (recupera el exceso) en vez de
       sumarlo.  Con presupuestos relativos el exceso de cada una de las 456
       interrupciones de linea se acumulaba (+1.7% por frame) y el estado del
       juego derivaba de fase respecto al hardware. */
    uint32_t base = g->frame_base;           /* reloj ideal del PPU, no el de la CPU */
    /* El reloj del PPU no debe quedar por delante de la CPU ni retrasarse mas de
       un frame (p.ej. tras cargar un savestate, que no serializa ninguno de los
       dos): en ese caso resincroniza con el contador de la CPU para no colgar el
       bucle con presupuestos negativos. */
    if ((int32_t)(base - g->cycle) > 0 ||
        (int32_t)(g->cycle - base) > (int32_t)(228u * line_cycles))
        base = g->cycle;
    g->frame_base = base + 228u * line_cycles;

    static int halted_vis = 0, halted_all = 0;
    ppu_frame_start(g);                      /* recarga puntos de referencia afines */
    apu_step(g, 0);

    for (int line = 0; line < 228; line++) {
        int vm = (g->ppu.dispstat >> 8) & 0xFF;
        if (line == 0) { halted_vis = halted_all = 0; }
        if (g->cst.halt) { halted_all++; if (line < 160) halted_vis++; }
        g->ppu.vcount = (uint16_t)line;
        /* GBATEK (4000004h): the H-Blank flag is toggled on every scanline
           (0..227); the visible part of the line starts out of HBlank. */
        g->ppu.hblank = false;

        /* DISPSTAT bits 0-1: bit0 VBlank (lineas 160-226), bit1 HBlank en la
           parte no visible; bit2 VCount match.  Bit1 lo mantiene el nucleo. */
        uint16_t st = (uint16_t)(g->ppu.dispstat & 0xFFF8);
        if (line >= 160 && line <= 226) st |= 0x0001;        /* VBlank (160..226, no 227) */
        if (line == vm)  st |= 0x0004;                      /* VCount match */
        g->ppu.dispstat = st;

        /* VBlank: GBATEK (4000004h) sets the V-Blank flag in line 160..226, and
           mGBA (GBA_VIDEO_VERTICAL_PIXELS) and VBA-M (VCOUNT == 160) both raise
           the VBlank IRQ / run the VBlank DMA when VCOUNT reaches 160, i.e. at
           the start of the first hidden line.  Firing it in line 159 ran the
           game's VBlank handler (OAM/scroll/palette copy) during the last
           visible line and corrupted it. */
        if (line == 160) {
            if (getenv("V160LOG")) fprintf(stderr, "[V160] f=%d ime=%d ie=%04X if=%04X dispstat=%04X I=%d halt=%d wmask=%04X cpsr=%08X\n",
                g->frame_count, g->ime, g->ie, g->if_reg, g->ppu.dispstat, (g->cpu.cpsr >> 7) & 1, g->cst.halt, g->cst.wait_mask, g->cpu.cpsr);
            if (g->ppu.dispstat & 0x0008) g->if_reg |= IF_VBLANK;
            g->frame_count++;
            /* VBlankIntrWait satisfied; a wait on another mask is woken by
               arm_execute when its own flag comes up. */
            if (g->cst.halt && g->cst.wait_mask == 0) g->cst.halt = false;
            dma_trigger(g, 1);                      /* VBlank-scheduled DMA */
        }
        /* VCount match IRQ */
        if ((g->ppu.dispstat & 0x0020) && line == vm) {
            g->if_reg |= IF_VCOUNT;
            if (getenv("IRQLOG")) fprintf(stderr, "[VCIRQ] f=%d line=%d vm=%d ime=%d ie=%04X I=%d halt=%d\n",
                g->frame_count, line, vm, g->ime, g->ie, (g->cpu.cpsr >> 7) & 1, g->cst.halt);
        }

        /* parte visible de la linea: la CPU corre hasta el limite absoluto y al
           acabar se renderiza la linea con los registros tal como han quedado */
        uint32_t vis_end = base + (uint32_t)line * line_cycles + hdraw_cycles;
        uint32_t seg0 = g->cycle;
        int vis_budget = (int)(vis_end - seg0);
        if (vis_budget < 0) vis_budget = 0;
        io_update_timers(g, (uint32_t)vis_budget);
        arm_execute(g, (uint32_t)vis_budget);
        sio_update(g, 0);
        apu_step(g, g->cycle - seg0);
        if (line < 160) ppu_render_line(g, line);

        /* HBlank: la CPU corre hasta el limite de la linea; DMA e IRQ de HBlank.
           Los cambios de BGxHOFS, WINx, BLDx hechos aqui afectan a la linea
           siguiente (efectos de HDMA como Pokédex / transiciones). */
        g->ppu.dispstat |= 0x0002;
        g->ppu.hblank = true;
        if (line < 160) dma_trigger(g, 2);          /* HBlank-scheduled DMA */
        /* GBATEK "Video Capture Mode": DMA3 timing 3 transfers once per
           scanline from VCOUNT=2 through VCOUNT=161. */
        if (line >= 2 && line <= 161) dma_capture_start(g);
        uint32_t hb_end = base + (uint32_t)(line + 1) * line_cycles;
        uint32_t seg1 = g->cycle;
        /* GBATEK does not pin down the exact margin; mGBA
           (src/gba/video.c _startHblank, "GBARaiseIRQ(..., cyclesLate - 6)",
           verified against hardware) serves the HBlank IRQ 6 cycles after the
           nominal line boundary, not at it.  A tight HBlank handler that
           rewrites registers per scanline (the shimmer/distorsion effects of
           the Pokemon/Fire Emblem intros) reads its registers one scanline too
           early without the margin.  The DMA is not delayed: only the IRQ. */
        uint32_t irq_at = seg1 + 6;
        if (irq_at > hb_end) irq_at = hb_end;
        int pre_budget = (int)(irq_at - seg1);
        if (pre_budget < 0) pre_budget = 0;
        io_update_timers(g, (uint32_t)pre_budget);
        arm_execute(g, (uint32_t)pre_budget);
        if (g->ppu.dispstat & 0x0010) g->if_reg |= IF_HBLANK;
        int hb_budget = (int)(hb_end - g->cycle);
        if (hb_budget < 0) hb_budget = 0;
        io_update_timers(g, (uint32_t)hb_budget);
        arm_execute(g, (uint32_t)hb_budget);
        sio_update(g, 0);
        apu_step(g, g->cycle - seg1);
        if (getenv("HLINE") && g->frame_count >= 1 && g->frame_count <= 2 && line < 60)
            fprintf(stderr, "[L] f=%d %3d halt=%d wmask=%04X if=%04X I=%d\n",
                g->frame_count, line, g->cst.halt, g->cst.wait_mask, g->if_reg, (g->cpu.cpsr >> 7) & 1);
    }
    if (getenv("HALTLOG")) fprintf(stderr, "[HALT] f=%d vis=%d all=%d\n", g->frame_count, halted_vis, halted_all);
    g->ppu.vcount = 0;
    /* Between frames the scanline status bits must be clear: the real LCD
       leaves VBlank/HBlank/VCount flags at 0 when line 0 starts. Keeping
       HBlank set here (as the loop leaves it on the last VBlank line) made
       games that time their boot with DISPSTAT see a spurious HBlank every
       frame boundary. */
    g->ppu.dispstat &= 0xFFF8;
}

void gba_run_frame(GBA *g) {
    run_frame_core(g);
}

/* cheats */
void gba_add_cheat(GBA *g, uint32_t addr, uint16_t value) {
    if (g->n_cheats < 100) {
        g->cheats[g->n_cheats].addr = addr & 0xFFFFFF;
        g->cheats[g->n_cheats].value = value;
        g->cheats[g->n_cheats].stored = 0;
        g->cheats[g->n_cheats].active = true;
        g->cheats[g->n_cheats].is_gameshark = false;
        g->n_cheats++;
    }
}
void gba_clear_cheats(GBA *g) { g->n_cheats = 0; }
void gba_apply_cheats(GBA *g) {
    for (int i = 0; i < g->n_cheats; i++) {
        if (!g->cheats[i].active) continue;
        uint32_t addr = g->cheats[i].addr;
        uint16_t v = g->cheats[i].value;
        if (addr >= 0x02000000 && addr < 0x02040000)
            gba_write16(g, addr, v);
        else if (addr >= 0x04000000 && addr < 0x04000400) {
            if ((addr & 3) == 0) gba_write16(g, addr, v);
        }
    }
}

int gba_save_state(GBA *g, const char *path) {
    static uint8_t buf[1 << 20];
    size_t n = 0;
    /* store header */
    memcpy(buf+n, "BARS", 4); n += 4;
    buf[n++] = 8;   /* version: 8 = per-game identity in the header */
    /* Identity: game code + ROM size.  A state may only be loaded back into
       the ROM it was taken from.  Without this a state from another game was
       applied as-is, which clobbered the backup type and crashed. */
    memcpy(buf+n, g->rom + 0xAC, 4); n += 4;             /* game code */
    memcpy(buf+n, &g->rom_size, sizeof(g->rom_size)); n += sizeof(g->rom_size);
    /* CPU */
    memcpy(buf+n, &g->cpu, sizeof(g->cpu)); n += sizeof(g->cpu);
    memcpy(buf+n, &g->cst, sizeof(g->cst)); n += sizeof(g->cst);
    memcpy(buf+n, &g->cycle, sizeof(g->cycle)); n += sizeof(g->cycle);
    /* mem */
    memcpy(buf+n, g->ewram, sizeof(g->ewram)); n += sizeof(g->ewram);
    memcpy(buf+n, g->iwram, sizeof(g->iwram)); n += sizeof(g->iwram);
    memcpy(buf+n, g->vram, sizeof(g->vram));   n += sizeof(g->vram);
    memcpy(buf+n, g->oam, sizeof(g->oam));     n += sizeof(g->oam);
    memcpy(buf+n, g->pal, sizeof(g->pal));     n += sizeof(g->pal);
    memcpy(buf+n, g->io, sizeof(g->io));       n += sizeof(g->io);
    memcpy(buf+n, g->io_raw, sizeof(g->io_raw)); n += sizeof(g->io_raw);
    memcpy(buf+n, g->save_mem, sizeof(g->save_mem)); n += sizeof(g->save_mem);
    memcpy(buf+n, &g->eeprom, sizeof(g->eeprom)); n += sizeof(g->eeprom);
    memcpy(buf+n, &g->ie, sizeof(g->ie)); n += sizeof(g->ie);
    memcpy(buf+n, &g->if_reg, sizeof(g->if_reg)); n += sizeof(g->if_reg);
    memcpy(buf+n, &g->ime, sizeof(g->ime)); n += sizeof(g->ime);
    memcpy(buf+n, &g->sio_cnt, sizeof(g->sio_cnt)); n += sizeof(g->sio_cnt);
    memcpy(buf+n, &g->sio_data, sizeof(g->sio_data)); n += sizeof(g->sio_data);
    memcpy(buf+n, &g->sio_deadline, sizeof(g->sio_deadline)); n += sizeof(g->sio_deadline);
    memcpy(buf+n, &g->ppu, sizeof(g->ppu)); n += sizeof(g->ppu);
    memcpy(buf+n, &g->timer, sizeof(g->timer)); n += sizeof(g->timer);
    memcpy(buf+n, &g->dma, sizeof(g->dma)); n += sizeof(g->dma);
    memcpy(buf+n, &g->apu, sizeof(g->apu)); n += sizeof(g->apu);
    memcpy(buf+n, &g->frameskip, sizeof(g->frameskip)); n += sizeof(g->frameskip);
    memcpy(buf+n, &g->rom_size, sizeof(g->rom_size)); n += sizeof(g->rom_size);
    memcpy(buf+n, &g->save_type, sizeof(g->save_type)); n += sizeof(g->save_type);
    memcpy(buf+n, &g->rtc, sizeof(g->rtc)); n += sizeof(g->rtc);

    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    fwrite(buf, 1, n, f);
    fclose(f);
    return 0;
}

int gba_load_state(GBA *g, const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    static uint8_t buf[1 << 20];
    size_t got = fread(buf, 1, sizeof(buf), f);
    fclose(f);
    size_t n = 0;
    if (got < 8) return -1;
    if (memcmp(buf+n, "BARS", 4) != 0) return -1;
    n += 4;
    int ver = buf[n++];
    if (ver != 8) return -1;
    /* Identity: refuse a state that belongs to a different ROM.  Applying a
       foreign state used to corrupt the backup type/size and crash. */
    if (n + 4 > got) return -1;
    if (memcmp(buf + n, g->rom + 0xAC, 4) != 0) return -1;
    n += 4;
    uint32_t st_rom_size;
    if (n + sizeof(st_rom_size) > got) return -1;
    memcpy(&st_rom_size, buf + n, sizeof(st_rom_size)); n += sizeof(st_rom_size);
    if (st_rom_size != g->rom_size) return -1;
    /* Cada campo se comprueba contra `got` antes de copiarlo: un savestate
       truncado (escritura interrumpida, copia a medias, fichero de otra
       version) antes se aceptaba como valido y cargaba memoria a ceros ->
       pantalla en blanco sin ningun aviso.  Ahora se rechaza. */
#define RD(dst, sz) do { if (n + (sz) > got) return -1; \
                         memcpy((dst), buf + n, (sz)); n += (sz); } while (0)
    RD(&g->cpu, sizeof(g->cpu));
    RD(&g->cst, sizeof(g->cst));
    RD(&g->cycle, sizeof(g->cycle));
    RD(g->ewram, sizeof(g->ewram));
    RD(g->iwram, sizeof(g->iwram));
    RD(g->vram, sizeof(g->vram));
    RD(g->oam, sizeof(g->oam));
    RD(g->pal, sizeof(g->pal));
    RD(g->io, sizeof(g->io));
    RD(g->io_raw, sizeof(g->io_raw));
    RD(g->save_mem, sizeof(g->save_mem));
    RD(&g->eeprom, sizeof(g->eeprom));
    RD(&g->ie, sizeof(g->ie));
    RD(&g->if_reg, sizeof(g->if_reg));
    RD(&g->ime, sizeof(g->ime));
    RD(&g->sio_cnt, sizeof(g->sio_cnt));
    RD(&g->sio_data, sizeof(g->sio_data));
    RD(&g->sio_deadline, sizeof(g->sio_deadline));
    RD(&g->ppu, sizeof(g->ppu));
    RD(&g->timer, sizeof(g->timer));
    RD(&g->dma, sizeof(g->dma));
    RD(&g->apu, sizeof(g->apu));
    RD(&g->frameskip, sizeof(g->frameskip));
    /* `rom_size` and `save_type` describe the cartridge, not the emulation
       state: they come from the loaded ROM and are NOT taken from the file
       (the state is only ever loaded into the ROM it was saved from).  The
       bytes are read and discarded to keep the offsets in sync; `save_size`
       is recomputed from `save_type` so the two can never desync (which is
       what wrote/read the .sav with the wrong size). */
    { uint32_t skip32; int skip_i;
      RD(&skip32, sizeof(skip32));
      RD(&skip_i, sizeof(skip_i)); }
    RD(&g->rtc, sizeof(g->rtc));
#undef RD
    gba_recompute_cart(g);
    flash_init(g);
    /* `io` restaura WAITCNT, pero las tablas de waitstates del bus y el buffer
       de prefetch son estado DERIVADO que solo se recalcula al escribir el
       registro. Sin esto, tras cargar un estado la emulacion cobra mal el coste
       de fetch (con WAITCNT=0x4017, prefetch ON) y el juego diverge en ~500
       frames. */
    bus_update_waitstates(g);
    return 0;
}
