/*
 * win32.c - native Win32 frontend (x64/x86), no SDL.
 *
 * BoycottAdvance Reborn on Windows uses only the APIs the original
 * BoycottAdvance used: a real Win32 window + menu bar (GDI), DirectSound
 * via the mm waveOut API, and WinMM joystick polling. This file owns the
 * HWND, the message loop, the audio stream and the frame loop; emulation
 * (gba.c), rendering (video.c GDI/D3D9) and the menus (gui.c) are shared
 * pure-C modules.
 *
 * The legacy SDL2 frontend (main.c) continues to build for non-Windows
 * platforms; this translation unit is compiled only for _WIN32.
 */
#ifdef _WIN32

#define _WIN32_WINNT 0x0600
#define _DEFAULT_SOURCE
#include "gba.h"
#include "fb.h"
#include "video.h"
#include "icon.h"
#include "gui.h"
#include "export.h"
#include "uiactions.h"
#include "audio_out.h"
#include <windows.h>
#include <mmsystem.h>
#include <commdlg.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

/* Keep the same keypad layout / defaults as the SDL frontend. */
enum { KP_A, KP_B, KP_SELECT, KP_START, KP_RIGHT, KP_LEFT, KP_UP, KP_DOWN, KP_R, KP_L, KP_COUNT };
static const char *KP_NAME[KP_COUNT] = {
    "A", "B", "Select", "Start", "Right", "Left", "Up", "Down", "R", "L" };
/* Default virtual-key code per keypad button. */
static const UINT KP_DEFAULT_VK[KP_COUNT] = {
    'A', 'S', VK_BACK, VK_RETURN,
    VK_RIGHT, VK_LEFT, VK_UP, VK_DOWN,
    'D', 'F' };
/* Default joystick assignments: face buttons A/B/Select/Start, POV = D-pad,
 * R/L on buttons 4/5. */
static const int JOY_DEFAULT[KP_COUNT] = {
    0, 1, 2, 3,
    JOY_POV_RIGHT, JOY_POV_LEFT, JOY_POV_UP, JOY_POV_DOWN,
    4, 5 };

/* ------------------------------------------------------------------ config */
typedef struct {
    int  zoom, scalemode, scanline, smooth, autothrottle;
    int  showfps, showfps_pct, frameskip, autoframeskip, sound_enable;
    int  owncaption;
    int  dsound_a, dsound_b, gbc_sound, reverse_stereo;
    int  vol_pct;                 /* volumen de salida, % (0..200) */
    int  mix_headroom;            /* margen de mezcla, % (25..100); 100 = recorte del hardware */
    int  record_audio;            /* volcar el flujo de audio a audio_dump.wav */
    int  audio_buf_ms;            /* objetivo de llenado del ring, en ms (25..150) */
    int  biosenable, biosfastboot, skipintros, autorun, flashid, state_slot;
    int  video_backend;
    int  sound_engine;            /* AUDIO_ENGINE_* selected in Options */
    int  keymap[KP_COUNT];        /* VK code per keypad button */
    int  joymap[KP_COUNT];        /* joystick: button or JOY_POV_* */
    char lastdir[512], rompath[512];
} Config;
static Config cfg;
static GBA   *g;
static int    g_paused;

/* GBA frame rate: 16.777216 MHz / (228 lines * 1232 cycles) = 59.7275 Hz. */
#define GBA_FRAME_MS 16.7427

/* ------------------------------------------------------------------ window */
static HWND        g_hwnd;
static HINSTANCE   g_inst;
static int         g_client_w, g_client_h;   /* last WM_SIZE */
static int         g_fs;                     /* fullscreen mode */
static DWORD       g_fs_style, g_fs_ex;
static RECT        g_fs_rect;
static volatile int g_quit;

/* ------------------------------------------------------------------ audio */
/* waveOut playback of the stream the APU mixer produces. A short ringing
 * buffer keeps the callback latency reasonable without dropping beats. */
#define AUDIO_FREQ 44100
#define AUDIO_CHANNELS 2
#define AUDIO_SAMPLES 1024          /* per fragment */
#define AUDIO_FRAGS   6

typedef struct {
    HWAVEOUT  hwo;
    WAVEHDR   hdr[AUDIO_FRAGS];
    int16_t  *buf[AUDIO_FRAGS];
    int       cur;
    HANDLE    thread, done;   /* refill thread + WOM_DONE event */
    volatile int closing;
} Audio;
static Audio g_audio;
/* TAB pulsado = fast-forward mientras se mantiene (sin throttle). */
static int ff_hold(void);

/* Grabacion del flujo que va al dispositivo (RecordAudio=1 en el .ini).
 * Es la senal tal cual sale del mezclador, con el mismo declick y volumen que
 * escucha el usuario, pero antes del driver: sirve para separar un problema de
 * generacion/mezcla de uno del camino de salida (DirectSound, waveOut, formato
 * del dispositivo).  Se escribe desde el hilo de audio, unico consumidor. */
static const char *exe_dir(void);   /* definido mas abajo, en la seccion .ini */
static FILE *wav_f;
static long   wav_bytes;
static int    wav_max_bytes = AUDIO_FREQ * 4 * 180;   /* tope: 3 minutos */

static void wav_put32(uint8_t *p, uint32_t v) { p[0]=v&0xFF; p[1]=(v>>8)&0xFF; p[2]=(v>>16)&0xFF; p[3]=(v>>24)&0xFF; }
static void wav_put16(uint8_t *p, uint16_t v) { p[0]=v&0xFF; p[1]=(v>>8)&0xFF; }

static void wav_open(void) {
    if (wav_f) return;
    char path[MAX_PATH];
    snprintf(path, sizeof path, "%saudio_dump.wav", exe_dir());
    wav_f = fopen(path, "wb");
    if (!wav_f) return;
    uint8_t h[44]; memset(h, 0, sizeof h);
    memcpy(h, "RIFF", 4); memcpy(h + 8, "WAVEfmt ", 8);
    wav_put32(h + 16, 16);              /* tamano del bloque fmt */
    wav_put16(h + 20, 1);               /* PCM */
    wav_put16(h + 22, 2);               /* estereo */
    wav_put32(h + 24, AUDIO_FREQ);
    wav_put32(h + 28, AUDIO_FREQ * 4);  /* bytes/s */
    wav_put16(h + 32, 4);               /* block align */
    wav_put16(h + 34, 16);              /* bits */
    memcpy(h + 36, "data", 4);
    wav_bytes = 0;
    fwrite(h, 1, sizeof h, wav_f);
}

static void wav_close(void) {
    if (!wav_f) return;
    uint8_t v[4];
    fflush(wav_f);
    fseek(wav_f, 4, SEEK_SET);  wav_put32(v, (uint32_t)(36 + wav_bytes)); fwrite(v, 1, 4, wav_f);
    fseek(wav_f, 40, SEEK_SET); wav_put32(v, (uint32_t)wav_bytes);        fwrite(v, 1, 4, wav_f);
    fclose(wav_f);
    wav_f = NULL;
}

static void wav_tap(const int16_t *dst, int frames) {
    if (!wav_f || wav_bytes >= wav_max_bytes) return;
    size_t n = (size_t)frames * 4;
    if (wav_bytes + (long)n > wav_max_bytes) n = (size_t)(wav_max_bytes - wav_bytes);
    if (fwrite(dst, 1, n, wav_f) != n) return;
    long prev = wav_bytes;
    wav_bytes += (long)n;
    /* Reescribir los tamanos cada 2 s: si el proceso muere sin pasar por
     * audio_close() (fin de tarea, cuelgue del driver) el fichero sigue siendo
     * un WAV valido.  Sin esto el header se queda a 0 y hay reproductores que
     * lo rechazan. */
    if (prev / (AUDIO_FREQ * 4) != wav_bytes / (AUDIO_FREQ * 4)) {
        long pos = ftell(wav_f);
        uint8_t v[4];
        fflush(wav_f);
        fseek(wav_f, 4, SEEK_SET);  wav_put32(v, (uint32_t)(36 + wav_bytes)); fwrite(v, 1, 4, wav_f);
        fseek(wav_f, 40, SEEK_SET); wav_put32(v, (uint32_t)wav_bytes);        fwrite(v, 1, 4, wav_f);
        fseek(wav_f, pos, SEEK_SET);
    }
}

/* Retro-captura (F9): anillo con los ultimos RETRO_SECS segundos del flujo ya
 * mezclado, que es exactamente lo que suena.  Sirve para capturar un instante
 * concreto despues de oirlo (un crujido, un chasquido), sin tener que empezar
 * a grabar antes.  Solo el hilo de audio toca el anillo; el teclado deja una
 * peticion y es ese mismo hilo quien escribe el fichero. */
#define RETRO_SECS  10
#define RETRO_FRAMES ((size_t)AUDIO_FREQ * RETRO_SECS)
static int16_t      *retro_buf;
static size_t        retro_pos, retro_n;
static volatile LONG retro_req;

static void retro_write_file(void) {
    if (retro_n == 0 || !retro_buf) return;
    char path[MAX_PATH];
    SYSTEMTIME st;
    GetLocalTime(&st);
    snprintf(path, sizeof path, "%sretro_%04d%02d%02d_%02d%02d%02d.wav", exe_dir(),
             st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    FILE *f = fopen(path, "wb");
    if (!f) return;
    uint32_t bytes = (uint32_t)(retro_n * 4);
    uint8_t h[44];
    memset(h, 0, sizeof h);
    memcpy(h, "RIFF", 4); memcpy(h + 8, "WAVEfmt ", 8);
    wav_put32(h + 4, 36 + bytes);
    wav_put32(h + 16, 16); wav_put16(h + 20, 1); wav_put16(h + 22, 2);
    wav_put32(h + 24, AUDIO_FREQ); wav_put32(h + 28, AUDIO_FREQ * 4);
    wav_put16(h + 32, 4); wav_put16(h + 34, 16);
    memcpy(h + 36, "data", 4); wav_put32(h + 40, bytes);
    fwrite(h, 1, sizeof h, f);
    size_t first = (retro_pos + RETRO_FRAMES - retro_n) % RETRO_FRAMES;
    size_t head = RETRO_FRAMES - first;
    if (head > retro_n) head = retro_n;
    fwrite(retro_buf + first * 2, 4, head, f);
    if (retro_n > head) fwrite(retro_buf, 4, retro_n - head, f);
    fclose(f);
    MessageBeep(MB_ICONASTERISK);   /* confirmacion audible de que se guardo */
}

static void retro_tap(const int16_t *dst, int frames) {
    if (!retro_buf) {
        retro_buf = (int16_t *)malloc(RETRO_FRAMES * 2 * sizeof(int16_t));
        if (!retro_buf) return;
        retro_pos = retro_n = 0;
    }
    size_t done = 0;
    while (done < (size_t)frames) {
        size_t chunk = RETRO_FRAMES - retro_pos;
        if (chunk > (size_t)frames - done) chunk = (size_t)frames - done;
        memcpy(retro_buf + retro_pos * 2, dst + done * 2, chunk * 4);
        retro_pos = (retro_pos + chunk) % RETRO_FRAMES;
        done += chunk;
        if (retro_n < RETRO_FRAMES) {
            retro_n += chunk;
            if (retro_n > RETRO_FRAMES) retro_n = RETRO_FRAMES;
        }
    }
    if (InterlockedExchange(&retro_req, 0)) retro_write_file();
}

/* Fill a fragment from the APU.  With the throttle off the emulation runs far
 * ahead of real time, so the ring fills much faster than the device drains it;
 * rather than muting (or letting it overflow) we decimate to the newest
 * fragment, so the sound keeps playing - fast and compressed, like other
 * fast-forward implementations - which is what players expect during long
 * intros.  Shared by the waveOut fallback and every audio_out engine. */
static void audio_render(int16_t *dst, int frames) {
    if (cfg.sound_enable && g) {
        if (cfg.autothrottle && !ff_hold()) {
            apu_mix(g, dst, frames);
        } else {
            int n = apu_drain_latest(dst, frames);
            if (n < frames)
                memset(dst + n * 2, 0, (size_t)(frames - n) * 2 * sizeof(int16_t));
        }
        if (cfg.reverse_stereo)
            for (int i = 0; i < frames; i++) {
                int16_t l = dst[i*2];
                dst[i*2] = dst[i*2+1];
                dst[i*2+1] = l;
            }
    } else {
        /* Sound disabled: drop whatever the APU produced and output silence. */
        while (apu_drain(dst, frames) > 0) { /* discard */ }
        memset(dst, 0, (size_t)frames * 2 * sizeof(int16_t));
    }
    wav_tap(dst, frames);
    retro_tap(dst, frames);
}
static void audio_fill(int16_t *dst) { audio_render(dst, AUDIO_SAMPLES); }
/* Callback shape expected by audio_out (interleaved stereo s16). */
static void audio_ao_fill(int16_t *dst, int frames, void *ud) { (void)ud; audio_render(dst, frames); }

/* True while any engine (waveOut fallback or audio_out) is playing. */
static int g_audio_active;

/* waveOut notifies completion by signalling an auto-reset event. Mixing and
 * re-queueing happen here, off the callback: MSDN forbids calling any waveOut
 * function (waveOutWrite included) from a waveOut callback, and several
 * drivers corrupt the stream when that rule is broken. */
static DWORD WINAPI audio_thread(LPVOID param) {
    Audio *a = (Audio *)param;
    for (;;) {
        WaitForSingleObject(a->done, 100);
        if (a->closing) break;
        audio_fill(a->buf[a->cur]);
        waveOutWrite(a->hwo, &a->hdr[a->cur], sizeof(WAVEHDR));
        a->cur = (a->cur + 1) % AUDIO_FRAGS;
    }
    return 0;
}

static void CALLBACK wave_proc(HWAVEOUT hwo, UINT uMsg, DWORD_PTR inst,
                               DWORD_PTR p1, DWORD_PTR p2) {
    (void)hwo; (void)p1; (void)p2;
    if (uMsg != WOM_DONE) return;
    SetEvent(((Audio *)inst)->done);
}

static int wave_open(void) {
    WAVEFORMATEX wf;
    memset(&wf, 0, sizeof wf);
    wf.wFormatTag = WAVE_FORMAT_PCM;
    wf.nChannels = AUDIO_CHANNELS;
    wf.nSamplesPerSec = AUDIO_FREQ;
    wf.wBitsPerSample = 16;
    wf.nBlockAlign = (WORD)(wf.nChannels * wf.wBitsPerSample / 8);
    wf.nAvgBytesPerSec = wf.nSamplesPerSec * wf.nBlockAlign;

    memset(&g_audio, 0, sizeof g_audio);
    g_audio.done = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!g_audio.done) return -1;
    if (waveOutOpen(&g_audio.hwo, WAVE_MAPPER, &wf, (DWORD_PTR)wave_proc,
                    (DWORD_PTR)&g_audio, CALLBACK_FUNCTION) != MMSYSERR_NOERROR) {
        CloseHandle(g_audio.done);
        g_audio.done = NULL;
        return -1;
    }
    for (int i = 0; i < AUDIO_FRAGS; i++) {
        g_audio.buf[i] = (int16_t *)calloc((size_t)AUDIO_SAMPLES * AUDIO_CHANNELS, sizeof(int16_t));
        g_audio.hdr[i].lpData = (LPSTR)g_audio.buf[i];
        g_audio.hdr[i].dwBufferLength = AUDIO_SAMPLES * AUDIO_CHANNELS * sizeof(int16_t);
        waveOutPrepareHeader(g_audio.hwo, &g_audio.hdr[i], sizeof(WAVEHDR));
        waveOutWrite(g_audio.hwo, &g_audio.hdr[i], sizeof(WAVEHDR));
    }
    g_audio.thread = CreateThread(NULL, 0, audio_thread, &g_audio, 0, NULL);
    if (g_audio.thread) SetThreadPriority(g_audio.thread, THREAD_PRIORITY_TIME_CRITICAL);
    return 0;
}
static void wave_close(void) {
    if (!g_audio.hwo) return;
    /* Stop the refill thread before resetting, or it can re-queue a buffer
       while waveOutReset is draining and waveOutClose then blocks. */
    g_audio.closing = 1;
    if (g_audio.thread) {
        if (g_audio.done) SetEvent(g_audio.done);   /* wake the thread promptly */
        WaitForSingleObject(g_audio.thread, 1000);
        CloseHandle(g_audio.thread);
        g_audio.thread = NULL;
    }
    waveOutReset(g_audio.hwo);
    for (int i = 0; i < AUDIO_FRAGS; i++) {
        if (g_audio.hdr[i].dwFlags & WHDR_PREPARED)
            waveOutUnprepareHeader(g_audio.hwo, &g_audio.hdr[i], sizeof(WAVEHDR));
        free(g_audio.buf[i]);
        g_audio.buf[i] = NULL;
    }
    waveOutClose(g_audio.hwo);
    g_audio.hwo = NULL;
    if (g_audio.done) { CloseHandle(g_audio.done); g_audio.done = NULL; }
}

/* Open the sound engine selected in Options -> Sound Engine.  The three
 * engines are loaded from their DLLs at run time; if the chosen one is
 * unavailable (DLL missing, no device) we fall back to the built-in waveOut
 * path so the emulator always has sound. */
static int  g_ao_fallback;      /* engine chosen by the user was unavailable */
static int  audio_open(void) {
    if (cfg.record_audio) wav_open();
    g_ao_fallback = 0;
    if (audio_out_open(cfg.sound_engine, AUDIO_FREQ, AUDIO_SAMPLES,
                       audio_ao_fill, NULL) == 0) {
        g_audio_active = 1;
        return 0;
    }
    g_ao_fallback = 1;
    if (wave_open() == 0) { g_audio_active = 1; return 0; }
    g_audio_active = 0;
    return -1;
}
static void audio_close(void) {
    if (g_ao_fallback) wave_close();
    else               audio_out_close();
    g_audio_active = 0;
    wav_close();
}
/* Reopen the device after the engine changes; keeps the emulation running. */
static void audio_reopen(void) {
    if (!cfg.sound_enable) return;
    audio_close();
    audio_open();
}

/* ------------------------------------------------------------------ keypad */
static uint16_t key_state(void) {
    uint16_t k = 0x03FF;
    for (int i = 0; i < KP_COUNT; i++) {
        int vk = cfg.keymap[i];
        if (vk >= 0 && (GetAsyncKeyState(vk) & 0x8000))
            k &= (uint16_t)~(1u << i);
    }
    k &= ctl_joy_poll(cfg.joymap);
    return k;
}

/* ------------------------------------------------------------------ .ini */
/* The config lives next to the executable, as the original did. Writing to
 * a bare relative name would drop it in the process working directory, which
 * for a shortcut or Start-menu launch is somewhere the user cannot find. If
 * the install directory is read-only (Program Files) we fall back to the
 * working directory so the settings still persist. */
static const char *ini_cwd_path(void) { return "boycottadvance-reborn.ini"; }
/* Directory of the running executable, with a trailing backslash ("" if it
   cannot be determined).  Data files (the INI, the BIOS dump) live next to the
   EXE, not in whatever directory the process happened to be started from. */
static const char *exe_dir(void) {
    static char dir[MAX_PATH];
    static int resolved = 0;
    if (!resolved) {
        char exe[MAX_PATH];
        DWORD n = GetModuleFileNameA(NULL, exe, sizeof exe);
        resolved = 1;
        dir[0] = 0;
        if (n > 0 && n < sizeof exe) {
            char *slash = strrchr(exe, '\\');
            if (slash) slash[1] = 0; else exe[0] = 0;
            snprintf(dir, sizeof dir, "%s", exe);
        }
    }
    return dir;
}

/* Resolve a data file: keep a relative path only when it really exists in the
   current directory, otherwise look next to the EXE.  Without this the BIOS
   dump is dropped whenever the CWD differs from the EXE directory (a shortcut,
   a file association, a drag-and-drop), and the core silently falls back to the
   HLE fast boot, which renders the intro differently. */
static void resolve_asset(const char *name, char *out, size_t n) {
    FILE *f = fopen(name, "rb");
    if (f) { fclose(f); snprintf(out, n, "%s", name); return; }
    snprintf(out, n, "%s%s", exe_dir(), name);
}

static const char *ini_path(void) {
    static char path[MAX_PATH];
    static int resolved = 0;
    if (!resolved) {
        resolved = 1;
        if (exe_dir()[0])
            snprintf(path, sizeof path, "%sboycottadvance-reborn.ini", exe_dir());
        else
            snprintf(path, sizeof path, "%s", ini_cwd_path());
    }
    return path;
}
static void ini_get(const char *path, const char *key, char *out, size_t n) {
    FILE *f = fopen(path, "rt"); out[0] = 0;
    if (!f) return;
    char line[512]; size_t klen = strlen(key);
    while (fgets(line, sizeof line, f)) {
        char *p = line;
        while (*p==' '||*p=='\t') p++;
        if (strncmp(p, key, klen)==0) {
            /* The key must be followed by a delimiter, otherwise a shorter
             * key would match a longer one (Key_R vs Key_Right). */
            char after = p[klen];
            if (after!=' ' && after!='\t' && after!='=' && after!='\r' &&
                after!='\n' && after!='\0') continue;
            p += klen; while (*p==' '||*p=='\t'||*p=='=') p++;
            char *v = p; while (*v && *v!='\r' && *v!='\n') v++; *v=0;
            snprintf(out, n, "%s", p); break;
        }
    }
    fclose(f);
}
static int ini_geti(const char *p, const char *k, int d) {
    char b[64]; ini_get(p, k, b, sizeof b); return b[0] ? atoi(b) : d;
}
static void cfg_load(const char *path) {
    memset(&cfg, 0, sizeof cfg);
    cfg.zoom         = ini_geti(path, "ScreenZoom", 3);
    cfg.scanline     = ini_geti(path, "Scanline", 0);
    cfg.autothrottle = ini_geti(path, "AutoThrottle", 1);
    cfg.showfps      = ini_geti(path, "ShowFPS", 1);
    /* Draw the window caption ourselves: some systems render the caption font
       as garbage for plain ASCII.  Set OwnCaption=0 to use the stock one. */
    cfg.owncaption   = ini_geti(path, "OwnCaption", 1);
    cfg.showfps_pct  = ini_geti(path, "ShowFPSPercent", 0);
    cfg.frameskip    = ini_geti(path, "FrameSkip", 0);
    cfg.autoframeskip= ini_geti(path, "AutoFrameSkip", 0);
    cfg.sound_enable = ini_geti(path, "SoundEnable", 1);
    cfg.mix_headroom = ini_geti(path, "MixerHeadroom", 100);
    cfg.record_audio = ini_geti(path, "RecordAudio", 0);
    cfg.audio_buf_ms = ini_geti(path, "AudioBufferMs", 70);
    if (cfg.audio_buf_ms < 25) cfg.audio_buf_ms = 25;
    if (cfg.audio_buf_ms > 150) cfg.audio_buf_ms = 150;
    cfg.gbc_sound    = ini_geti(path, "GameboySoundEnable", 1);
    cfg.dsound_a     = ini_geti(path, "DirectSoundAEnable", 1);
    cfg.dsound_b     = ini_geti(path, "DirectSoundBEnable", 1);
    cfg.biosenable   = ini_geti(path, "BIOSEnable", 1);
    cfg.biosfastboot = ini_geti(path, "BIOSFastBoot", 0);
    cfg.skipintros   = ini_geti(path, "SkipIntros", 0);
    cfg.autorun      = ini_geti(path, "AutoRun", 1);
    cfg.flashid      = ini_geti(path, "FlashROMId", 0);
    cfg.state_slot   = ini_geti(path, "StateSlot", 0);
    if (cfg.state_slot < 0 || cfg.state_slot >= M_SLOT_COUNT) cfg.state_slot = 0;
    cfg.video_backend= ini_geti(path, "VideoBackend", VID_GDI);
    cfg.sound_engine = ini_geti(path, "SoundEngine", AUDIO_ENGINE_DSOUND);
    if (cfg.sound_engine < 0 || cfg.sound_engine >= AUDIO_ENGINE_COUNT) cfg.sound_engine = AUDIO_ENGINE_DSOUND;
    cfg.smooth       = ini_geti(path, "SmoothEmulation", 0);
    cfg.scalemode    = ini_geti(path, "ScaleMode", 0);
    cfg.reverse_stereo= ini_geti(path, "ReverseStereo", 0);
    cfg.vol_pct      = ini_geti(path, "VolumePercent", 100);
    if (cfg.vol_pct < 0) cfg.vol_pct = 0;
    if (cfg.vol_pct > 200) cfg.vol_pct = 200;
    ini_get(path, "RomPath", cfg.lastdir, sizeof cfg.lastdir);
    if (!cfg.lastdir[0]) snprintf(cfg.lastdir, sizeof cfg.lastdir, ".");
    for (int i = 0; i < KP_COUNT; i++) {
        char key[32]; snprintf(key, sizeof key, "Key_%s", KP_NAME[i]);
        cfg.keymap[i] = (int)ini_geti(path, key, (int)KP_DEFAULT_VK[i]);
    }
    for (int i = 0; i < KP_COUNT; i++) {
        char key[32]; snprintf(key, sizeof key, "JoyGBA_%s", KP_NAME[i]);
        cfg.joymap[i] = ini_geti(path, key, JOY_DEFAULT[i]);
    }
}
/* Write the config atomically: a temp file followed by a replace, so an
 * interrupted or failed write cannot truncate a good config (the reference
 * frontend does the same with its prefs). */
static int cfg_save(const char *path) {
    char tmp[MAX_PATH + 8];
    if ((size_t)snprintf(tmp, sizeof tmp, "%s.tmp", path) >= sizeof tmp) return 0;
    FILE *f = fopen(tmp, "wt"); if (!f) return 0;
    int ok = 1;
    if (fprintf(f,
      "ScreenZoom %d\nScanline %d\nAutoThrottle %d\nShowFPS %d\nShowFPSPercent %d\n"
      "FrameSkip %d\nAutoFrameSkip %d\nSoundEnable %d\nGameboySoundEnable %d\n"
      "DirectSoundAEnable %d\nDirectSoundBEnable %d\nBIOSEnable %d\nBIOSFastBoot %d\n"
      "SkipIntros %d\nAutoRun %d\nFlashROMId %d\nStateSlot %d\nVideoBackend %d\n"
      "SoundEngine %d\nSmoothEmulation %d\nScaleMode %d\nReverseStereo %d\n"
      "VolumePercent %d\nMixerHeadroom %d\nRecordAudio %d\nAudioBufferMs %d\nOwnCaption %d\nRomPath %s\n",
      cfg.zoom, cfg.scanline, cfg.autothrottle, cfg.showfps, cfg.showfps_pct,
      cfg.frameskip, cfg.autoframeskip, cfg.sound_enable, cfg.gbc_sound,
      cfg.dsound_a, cfg.dsound_b, cfg.biosenable, cfg.biosfastboot,
      cfg.skipintros, cfg.autorun, cfg.flashid, cfg.state_slot,
      cfg.video_backend, cfg.sound_engine, cfg.smooth, cfg.scalemode, cfg.reverse_stereo,
      cfg.vol_pct, cfg.mix_headroom, cfg.record_audio, cfg.audio_buf_ms, cfg.owncaption, cfg.lastdir) < 0) ok = 0;
    for (int i = 0; i < KP_COUNT; i++)
        if (fprintf(f, "Key_%s %d\n", KP_NAME[i], cfg.keymap[i]) < 0) ok = 0;
    for (int i = 0; i < KP_COUNT; i++)
        if (fprintf(f, "JoyGBA_%s %d\n", KP_NAME[i], cfg.joymap[i]) < 0) ok = 0;
    if (fclose(f) != 0) ok = 0;
    if (!ok || !MoveFileExA(tmp, path,
                            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileA(tmp);
        return 0;
    }
    return 1;
}
/* Persist immediately whenever a setting changes, so a setting is never lost
 * if the emulator is killed (the real BIOS can spin, and a force-close must
 * not throw away the user's choices). Falls back to the working directory
 * when the install directory is not writable. */
static void save_cfg(void) {
    if (cfg_save(ini_path())) return;
    if (strcmp(ini_path(), ini_cwd_path()) != 0) cfg_save(ini_cwd_path());
}

/* Load from next to the executable; if that file does not exist, accept a
 * config left in the working directory by an older build. */
static void cfg_load_best(void) {
    cfg_load(ini_path());
    if (strcmp(ini_path(), ini_cwd_path()) != 0) {
        FILE *probe = fopen(ini_path(), "rt");
        if (!probe) {
            FILE *old = fopen(ini_cwd_path(), "rt");
            if (old) { fclose(old); cfg_load(ini_cwd_path()); }
        } else fclose(probe);
    }
}

/* ------------------------------------------------------------------ messages */
static void msgbox(const char *t, const char *b) { gui_native_message(t, b); }

/* Sleep the rest of a frame budget and spin the last millisecond: Sleep() has
 * 1 ms granularity and returns early, which makes the frame run slightly fast. */
static void frame_wait(double ms) {
    LARGE_INTEGER f, t0;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t0);
    long long need = (long long)(ms * 1e-3 * (double)f.QuadPart);
    if (ms > 1.5) Sleep((DWORD)(ms - 1.0));
    LARGE_INTEGER t;
    do { QueryPerformanceCounter(&t); } while (t.QuadPart - t0.QuadPart < need);
}

/* Window title: version plus the loaded cartridge (game code + file name).
 * Only touches the OS when the text changes. */
static char  s_title[512];
static float s_last_fps;

/* ASCII -> UTF-16, one byte per unit.  The caption is folded to ASCII first, so
 * no codepage conversion is involved and Windows cannot reinterpret the bytes:
 * a ROM name with an accent used to reach the text layer as UTF-8 and come out
 * as mojibake (CJK glyphs on a Japanese or Chinese codepage). */
static void widen_ascii(const char *s, wchar_t *w, int n) {
    int i;
    for (i = 0; s[i] && i < n - 1; i++) w[i] = (wchar_t)(unsigned char)s[i];
    w[i] = 0;
}

static void set_title(const char *s) {
    wchar_t w[512];
    char a[512];
    if (!g_hwnd) return;
    fb_ascii_fold(s, a, sizeof a);
    widen_ascii(a, w, 512);
    SetWindowTextW(g_hwnd, w);
    RedrawWindow(g_hwnd, NULL, NULL, RDW_FRAME | RDW_INVALIDATE);
}

/* The caption text is drawn here rather than left to Windows: on some systems
 * the non-client area comes out as garbage (stale backing store, or a theme
 * caption font that renders our ASCII with the wrong glyphs), and the frame is
 * repainted often enough that it shows.  Only the text strip is touched; the
 * frame, the icon and the min/max/close buttons stay Windows'. */
static HFONT s_capfont;

/* Left edge of the caption buttons, in window coordinates: ask Windows with
 * WM_NCHITTEST so the theme and the DPI decide, not a guess. */
static int caption_buttons_x(HWND h) {
    RECT wr;
    int x;
    GetWindowRect(h, &wr);
    for (x = wr.right - 2; x > wr.left; x -= 4) {
        LRESULT ht = SendMessageW(h, WM_NCHITTEST, 0,
                                  MAKELPARAM((short)x, (short)(wr.top + 4)));
        if (ht != HTCLOSE && ht != HTMAXBUTTON && ht != HTMINBUTTON && ht != HTHELP)
            return x - wr.left;
    }
    return wr.right - wr.left;
}

static void caption_paint(HWND h) {
    int bord = GetSystemMetrics(SM_CXFRAME) + GetSystemMetrics(SM_CXPADDEDBORDER);
    int act  = (GetActiveWindow() == h);
    int right, iconw, cap;
    POINT pt = { 0, 0 };
    RECT wr, r, tr;
    wchar_t w[512];
    HDC dc;
    HICON ic;

    if (!cfg.owncaption || !s_title[0]) return;
    if (!(GetWindowLongPtrW(h, GWL_STYLE) & WS_CAPTION)) return;   /* fullscreen */
    if (IsIconic(h)) return;
    /* The caption strip is everything above the client area minus the menu bar
       (the menu is non-client too): SM_CYCAPTION alone is smaller than the
       themed title bar on Windows 10/11. */
    GetWindowRect(h, &wr);
    ClientToScreen(h, &pt);
    if (GetMenu(h)) {
        MENUBARINFO mbi;
        mbi.cbSize = sizeof mbi;
        /* The caption ends exactly where the menu bar starts; subtracting
           SM_CYMENU from the client top leaves part of the themed menu bar
           covered on Windows 10/11. */
        if (GetMenuBarInfo(h, OBJID_MENU, 0, &mbi) && mbi.rcBar.bottom > mbi.rcBar.top)
            cap = (int)(mbi.rcBar.top - wr.top);
        else
            cap = pt.y - wr.top - GetSystemMetrics(SM_CYMENU);
    } else {
        cap = pt.y - wr.top;
    }
    right = caption_buttons_x(h);
    r.left = bord; r.top = 0;
    r.right = right - 2;
    r.bottom = cap;
    if (r.right <= r.left + 4 || cap < 8) return;
    dc = GetWindowDC(h);
    if (!dc) return;

    HBRUSH bg = CreateSolidBrush(GetSysColor(act ? COLOR_ACTIVECAPTION
                                                 : COLOR_INACTIVECAPTION));
    FillRect(dc, &r, bg);
    DeleteObject(bg);

    iconw = 0;
    ic = (HICON)SendMessageW(h, WM_GETICON, ICON_SMALL, 0);
    if (!ic) ic = (HICON)GetClassLongPtrW(h, GCLP_HICONSM);
    if (ic) {
        DrawIconEx(dc, r.left + 2, (cap - 16) / 2, ic, 16, 16, 0, NULL, DI_NORMAL);
        iconw = 20;
    }

    if (!s_capfont) {
        /* Named faces, not the system caption/menu LOGFONT: on a machine whose
           caption font maps ASCII to CJK glyphs, lfMenuFont is the broken one
           too, while these render correctly (verified on the affected build). */
        static const wchar_t *faces[] = { L"Segoe UI", L"Tahoma", L"Arial" };
        int h = -MulDiv(9, GetDeviceCaps(dc, LOGPIXELSY), 72);
        for (int i = 0; i < 3 && !s_capfont; i++)
            s_capfont = CreateFontW(h, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET,
                                    OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                                    CLEARTYPE_QUALITY, VARIABLE_PITCH, faces[i]);
    }
    if (s_capfont) {
        HGDIOBJ old = SelectObject(dc, s_capfont);
        widen_ascii(s_title, w, 512);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, GetSysColor(act ? COLOR_CAPTIONTEXT
                                         : COLOR_INACTIVECAPTIONTEXT));
        tr.left = r.left + 2 + iconw; tr.top = 0;
        tr.right = r.right - 4; tr.bottom = cap;
        DrawTextW(dc, w, -1, &tr, DT_SINGLELINE | DT_VCENTER |
                                  DT_END_ELLIPSIS | DT_NOPREFIX);
        SelectObject(dc, old);
    }
    ReleaseDC(h, dc);
}

/* Diagnostico del camino de audio: una linea cada medio segundo en
 * audio_diag.log, junto al .ini.  Separa un problema de mezcla (sin
 * underruns: la senal generada ya viene mal) de uno de entrega (underruns o
 * drops: el ring se vacia o se llena).  `held` y `mixed` son por intervalo, asi
 * que held/mixed es la fraccion de muestras que no eran audio real. */
static void audio_diag_log(float fps) {
    static FILE *f;
    static int inited;
    static ApuStats last;
    static uint32_t t0;
    if (!inited) {
        inited = 1;
        char path[MAX_PATH];
        const char *ini = ini_path();
        const char *sl = strrchr(ini, '/');
        if (!sl) sl = strrchr(ini, '\\');
        if (sl) snprintf(path, sizeof path, "%.*saudio_diag.log", (int)(sl - ini + 1), ini);
        else snprintf(path, sizeof path, "audio_diag.log");
        f = fopen(path, "wt");
        if (f) {
            fprintf(f, "# t_s fps underruns drops held mixed avail | ajustes: headroom=%d%% volumen=%d%% motor=%d buffer=%dms\n",
                    cfg.mix_headroom, cfg.vol_pct, cfg.sound_engine, cfg.audio_buf_ms);
            fflush(f);
        }
    }
    if (!f) return;
    ApuStats s;
    apu_stats(&s);
    uint32_t now = GetTickCount();
    if (!t0) t0 = now;
    fprintf(f, "%.1f %.1f %u %u %u %u %d\n", (now - t0) / 1000.0, fps,
            s.underruns - last.underruns, s.drops - last.drops,
            s.held - last.held, s.mixed - last.mixed, apu_available());
    fflush(f);
    last = s;
}

static void update_title(float fps) {
    s_last_fps = fps;
    /* The caption is the fixed English title and nothing else.  Anything taken
     * from the cartridge (file name, game code) came back rendered as CJK
     * glyphs on some systems, and the fps changed dozens of times a second and
     * repainted the frame (the OSD shows it). */
    if (!strcmp(s_title, GBA_TITLE)) return;
    snprintf(s_title, sizeof s_title, "%s", GBA_TITLE);
    set_title(s_title);
}

static void load_rom(const char *path) {
    /* Flush the battery of the ROM being replaced before its state is gone. */
    if (g->rom_size > 0 && cfg.rompath[0]) gba_save_battery(g, cfg.rompath);
    if (gba_load_rom(g, path)) {
        snprintf(cfg.rompath, sizeof cfg.rompath, "%s", path);
        const char *sl = strrchr(path,'/'); if (!sl) sl = strrchr(path,'\\');
        if (sl) { size_t n = sl-path; if (n<sizeof cfg.lastdir) { memcpy(cfg.lastdir,path,n); cfg.lastdir[n]=0; } }
        gba_reset(g); g_paused = 0;
        update_title(0.0f);
    } else msgbox("Error", "Cannot load ROM file.");
}

/* The savestate belongs to one specific ROM: it is stored next to the ROM as
   "<rom>.ss<slot>".  A shared "state<N>.sav" name (one file for every game)
   made Load State pull another game's state, which clobbered the backup type
   and crashed.  The extension differs from the battery ".sav" so the two are
   never confused. */
static void state_path_slot(char *b, size_t n, int slot) {
    if (cfg.rompath[0])   snprintf(b, n, "%s.ss%d", cfg.rompath, slot);
    else if (exe_dir()[0]) snprintf(b, n, "%sstate%d.sav", exe_dir(), slot);
    else                  snprintf(b, n, "state%d.sav", slot);
}
static void state_path(char *b, size_t n) {
    state_path_slot(b, n, cfg.state_slot);
}

/* Menu label for a slot: shortcut, plus the date and time the file was last
 * written so the user can tell the slots apart without loading them. */
static const char *slot_text(int slot, int for_save) {
    /* Two buffers: build_menu asks for the load and save labels back to back. */
    static char bufs[2][96];
    char *buf = bufs[for_save ? 1 : 0];
    char key[16] = "";
    char path[600];
    if (slot < 9) {
        if (for_save) snprintf(key, sizeof key, "  (Shift+F%d)", slot + 1);
        else          snprintf(key, sizeof key, "  (F%d)", slot + 1);
    }
    state_path_slot(path, sizeof path, slot);
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (GetFileAttributesExA(path, GetFileExInfoStandard, &fa)) {
        FILETIME ft = fa.ftLastWriteTime, lt;
        SYSTEMTIME st;
        if (FileTimeToLocalFileTime(&ft, &lt) && FileTimeToSystemTime(&lt, &st)) {
            snprintf(buf, sizeof bufs[0], "Slot %d%s   %04d-%02d-%02d %02d:%02d",
                     slot, key, st.wYear, st.wMonth, st.wDay,
                     st.wHour, st.wMinute);
            return buf;
        }
    }
    snprintf(buf, sizeof bufs[0], "Slot %d%s   empty", slot, key);
    return buf;
}

static void state_save_slot(int slot) {
    char p[600];
    state_path_slot(p, sizeof p, slot);
    gba_save_state(g, p);
}
static void state_load_slot(int slot) {
    char p[600];
    state_path_slot(p, sizeof p, slot);
    if (gba_load_state(g, p) != 0) msgbox("Load State", "No savestate for this slot.");
}
static const char *save_type_name(int t) {
    switch (t) {
    case SAVE_SRAM:     return "SRAM 32KB";
    case SAVE_FLASH64:  return "Flash 64KB";
    case SAVE_FLASH128: return "Flash 128KB";
    case SAVE_EEPROM:   return "EEPROM";
    default:            return "none";
    }
}

static void show_rom_info(void) {
    char b[1024];
    snprintf(b,sizeof b,
        "FileName : %s\nTitle    : %.16s\nSize     : %u bytes (%u KB)\n"
        "Save type: %s\nBackup size: %u bytes",
        cfg.rompath[0]?cfg.rompath:"(none)", g->rom_title, g->rom_size,
        g->rom_size/1024, save_type_name(g->save_type), g->save_size);
    msgbox("ROM Info", b);
}
/* The About box doubles as the caption diagnostic: it shows the string we set
 * and the code units Windows stored for the window, so a caption that comes out
 * garbled can be told apart from a title we built wrong. */
static void show_about(void) {
    char body[2048];
    snprintf(body, sizeof body,
      GBA_TITLE "\nClean-room reconstruction of BoycottAdvance 0.2.8\n"
      "with a complete ARM7TDMI core and BIOS SWI emulation.\n"
      "Windows build: native GDI/Direct3D9, waveOut audio, no SDL.\n\n"
      "Original authors:\n"
      "  Julien Frelat \"Gollum\" (main emulation, GBA core, GUI,\n"
      "  Win32 port, documentation)\n"
      "  Contributors: Anarko, Fitzy, Dysfunction, Perfect Dark,\n"
      "  SMY, Niels Wagenaar, Forgotten, Champipi\n\n"
      "Original BoycottAdvance was cardware: if you liked it,\n"
      "please send a postcard. Keep crediting the authors.");
    msgbox("About", body);
}
static void show_history(void) {
    /* Show only the changes of the current release, as the user expects. */
    static const char *hist =
      GBA_TITLE "\n\n"
      "What's new in " GBA_VERSION ":\n"
      "  - Eragon boots: the VBlank\n"
      "    interrupt is no longer armed\n"
      "    before the game installs its\n"
      "    handler (it hung on a white\n"
      "    screen). BA_PREARM=1 restores\n"
      "    the old pre-arming.\n"
      "  - The IRQ handler pointer is\n"
      "    read from 0x03007FFC.\n"
      "  - Hold TAB to fast-forward.\n"
      "  - Output volume: - and = on the\n"
      "    keyboard in 10 % steps.\n"
      "  - F10 screenshot, F11 fullscreen,\n"
      "    F12 About, P pause.";
    msgbox("History", hist);
}
static void reset_keys(void) {
    memcpy(cfg.keymap, KP_DEFAULT_VK, sizeof cfg.keymap);
}
static void reset_joystick(void) {
    memcpy(cfg.joymap, JOY_DEFAULT, sizeof cfg.joymap);
}

/* Human-readable names shown in the Controls menu. */
static const char *vk_name(int vk) {
    static char buf[24];
    switch (vk) {
    case VK_RETURN: return "Enter";
    case VK_BACK:   return "Backspace";
    case VK_TAB:    return "Tab";
    case VK_SPACE:  return "Space";
    case VK_ESCAPE: return "Esc";
    case VK_LEFT:   return "Left";
    case VK_RIGHT:  return "Right";
    case VK_UP:     return "Up";
    case VK_DOWN:   return "Down";
    case VK_SHIFT:  return "Shift";
    case VK_CONTROL:return "Ctrl";
    case VK_MENU:   return "Alt";
    }
    if (vk >= VK_F1 && vk <= VK_F12) { snprintf(buf, sizeof buf, "F%d", vk - VK_F1 + 1); return buf; }
    if (vk >= 0x20 && vk < 0x7F) { buf[0] = (char)vk; buf[1] = 0; return buf; }
    snprintf(buf, sizeof buf, "VK %d", vk);
    return buf;
}
static const char *joy_name(int kp) {
    static char buf[24];
    int v = cfg.joymap[kp];
    switch (v) {
    case JOY_POV_UP:    return "POV Up";
    case JOY_POV_RIGHT: return "POV Right";
    case JOY_POV_DOWN:  return "POV Down";
    case JOY_POV_LEFT:  return "POV Left";
    }
    snprintf(buf, sizeof buf, "Button %d", v);
    return buf;
}
static void toggle_fullscreen(void) {
    g_fs = !g_fs;
    if (g_fs) {
        GetWindowRect(g_hwnd, &g_fs_rect);
        g_fs_style = GetWindowLongPtr(g_hwnd, GWL_STYLE);
        g_fs_ex    = GetWindowLongPtr(g_hwnd, GWL_EXSTYLE);
        SetWindowLongPtr(g_hwnd, GWL_STYLE, g_fs_style & ~(WS_CAPTION|WS_THICKFRAME));
        SetWindowLongPtr(g_hwnd, GWL_EXSTYLE, g_fs_ex & ~(WS_EX_DLGMODALFRAME|WS_EX_CLIENTEDGE|WS_EX_STATICEDGE));
        SetWindowPos(g_hwnd, HWND_TOP, 0, 0,
            GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN),
            SWP_FRAMECHANGED|SWP_SHOWWINDOW);
    } else {
        SetWindowLongPtr(g_hwnd, GWL_STYLE, g_fs_style);
        SetWindowLongPtr(g_hwnd, GWL_EXSTYLE, g_fs_ex);
        SetWindowPos(g_hwnd, HWND_TOP, g_fs_rect.left, g_fs_rect.top,
            g_fs_rect.right-g_fs_rect.left, g_fs_rect.bottom-g_fs_rect.top,
            SWP_FRAMECHANGED|SWP_SHOWWINDOW);
    }
}
static void save_screenshot(void) {
    if (!g || g->rom_size == 0) return;
    FILE *f = fopen("shot.ppm","wb");
    if (!f) return;
    fwrite("P6\n240 160\n255\n",1,14,f);
    for (int y2=0;y2<SCREEN_H;y2++) for (int x2=0;x2<SCREEN_W;x2++) {
        uint16_t c = g->ppu.frame[y2*SCREEN_W+x2];
        int r5=c&0x1F, g5=(c>>5)&0x1F, b5=(c>>10)&0x1F;   /* 5->8: replicate top bits */
        fputc((r5<<3)|(r5>>2),f); fputc((g5<<3)|(g5>>2),f); fputc((b5<<3)|(b5>>2),f);
    }
    fclose(f);
}

/* ------------------------------------------------------------------ actions */
static void do_action(int id);
static int  item_checked(int id);
static const char *vk_name(int vk);
static const char *joy_name(int kp);
static void gui_cb_action(int id)   { do_action(id); save_cfg(); }
static int  gui_cb_checked(int id)  { return item_checked(id); }
static void gui_cb_loadrom(const char *path) { load_rom(path); }
static void gui_cb_setbios(const char *path) { gba_load_bios(g, path); save_cfg(); }
static void gui_cb_pause(void)  { /* waveOut flows continuously; no need */ }
static void gui_cb_resume(void) { }
static const char *gui_cb_keyname(int kp) { return vk_name(cfg.keymap[kp]); }
static const char *gui_cb_joyname(int kp) { return joy_name(kp); }
static int  gui_cb_keyget(int kp) { return cfg.keymap[kp]; }
static void gui_cb_keyset(int kp, int vk) { cfg.keymap[kp] = vk; save_cfg(); }
static int  gui_cb_joyget(int kp) { return cfg.joymap[kp]; }
static void gui_cb_joyset(int kp, int v) { cfg.joymap[kp] = v; save_cfg(); }

/* ------------------------------------------------------------------ key capture */
/* The menu item arms a capture and returns; the next key or joystick event
 * on the emulator window is bound. Capture is deliberately non-modal so the
 * window keeps receiving input (a modal message box would swallow it). */
static int key_capture = -1;
static int joy_capture = -1;

static void capture_key(int kp) {
    key_capture = kp;
    joy_capture = -1;
    SetWindowTextA(g_hwnd, "BoycottAdvance Reborn  -  press a key to map (ESC cancels)");
}
static void on_key_assign(int vk) {
    if (key_capture < 0) return;
    if (vk == VK_ESCAPE) { key_capture = -1; update_title(s_last_fps); return; }
    cfg.keymap[key_capture] = vk;
    key_capture = -1;
    update_title(s_last_fps);
    gui_native_sync();
    save_cfg();
}
static void capture_joy(int kp) {
    joy_capture = kp;
    key_capture = -1;
    SetWindowTextA(g_hwnd, "BoycottAdvance Reborn  -  press a joystick button to map (ESC cancels)");
}
static void on_joy_assign(int value) {
    if (joy_capture < 0) return;
    cfg.joymap[joy_capture] = value;
    joy_capture = -1;
    update_title(s_last_fps);
    gui_native_sync();
    save_cfg();
}
/* Called every frame while a joystick capture is armed: bind the first
 * newly pressed button, or the POV direction if the hat is moved. */
static void poll_joy_capture(void) {
    if (joy_capture < 0) return;
    static int prev_buttons = 0;
    int buttons = 0, pov = 0;
    if (!ctl_joy_raw(&buttons, &pov)) return;
    if (GetAsyncKeyState(VK_ESCAPE) & 0x8000) { joy_capture = -1; update_title(s_last_fps); return; }
    int newly = buttons & ~prev_buttons;
    prev_buttons = buttons;
    if (newly) {
        int b = 0; while (b < JOY_MAX_BUTTONS && !(newly & (1 << b))) b++;
        on_joy_assign(b);
    } else if (pov) {
        on_joy_assign(pov);
    }
}

/* Resize the window so the *client area* is exactly SCREEN_W x SCREEN_H times
 * the zoom. SetWindowPos takes window dimensions: sizing it with the bare
 * client size crops the picture by the frame/caption width. A maximized
 * window ignores SetWindowPos, so restore it first. */
static void resize_for_zoom(void) {
    if (g_fs) return;                       /* fullscreen: client = screen */
    if (IsZoomed(g_hwnd)) ShowWindow(g_hwnd, SW_RESTORE);
    RECT r = { 0, 0, SCREEN_W * cfg.zoom, SCREEN_H * cfg.zoom };
    AdjustWindowRectEx(&r, (DWORD)GetWindowLongPtrA(g_hwnd, GWL_STYLE), TRUE,
                       (DWORD)GetWindowLongPtrA(g_hwnd, GWL_EXSTYLE));
    SetWindowPos(g_hwnd, NULL, 0, 0, r.right - r.left, r.bottom - r.top,
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

/* Volumen de salida: ids contiguos M_VOL0..M_VOL200 con estos porcentajes. */
static int vol_pct_from_id(int id) {
    static const int pct[] = { 0, 25, 50, 75, 100, 150, 200 };
    return pct[id - M_VOL0];
}
static void vol_set(int pct) {
    if (pct < 0) pct = 0;
    if (pct > 200) pct = 200;
    if (pct == cfg.vol_pct) return;
    cfg.vol_pct = pct;
    apu_set_volume(pct);
    save_cfg();            /* the keyboard -/= path has no menu action to do it */
}
static int ff_hold(void) { return (GetAsyncKeyState(VK_TAB) & 0x8000) != 0; }
/* -/= bajan y suben el volumen 10 % (flancos, para no repetir al mantener). */
static void poll_volume_keys(void) {
    static int prev_minus, prev_plus, prev_lb, prev_rb;
    int minus = (GetAsyncKeyState(VK_OEM_MINUS) & 0x8000) != 0;
    int plus  = (GetAsyncKeyState(VK_OEM_PLUS)  & 0x8000) != 0;
    int lb    = (GetAsyncKeyState(VK_OEM_4)     & 0x8000) != 0;   /* [ */
    int rb    = (GetAsyncKeyState(VK_OEM_6)     & 0x8000) != 0;   /* ] */
    if (minus && !prev_minus) vol_set(cfg.vol_pct - 10);
    if (plus  && !prev_plus)  vol_set(cfg.vol_pct + 10);
    /* [ y ] ajustan el margen de mezcla sin tocar el .ini y sin reiniciar: es
     * la forma de comparar de oido si el recorte del DAC es lo que suena. */
    if (lb && !prev_lb) { cfg.mix_headroom = cfg.mix_headroom > 25 ? cfg.mix_headroom - 10 : 25;
                          apu_set_headroom(cfg.mix_headroom); save_cfg(); }
    if (rb && !prev_rb) { cfg.mix_headroom = cfg.mix_headroom < 100 ? cfg.mix_headroom + 10 : 100;
                          apu_set_headroom(cfg.mix_headroom); save_cfg(); }
    prev_minus = minus; prev_plus = plus; prev_lb = lb; prev_rb = rb;
}

static void do_action(int id) {
    switch (id) {
    case M_LOADROM:  gui_native_open_rom(); break;
    case M_ROMINFO:  show_rom_info(); break;
    case M_AUTORUN:  cfg.autorun = !cfg.autorun; break;
    case M_RUNPAUSE: g_paused = !g_paused; break;
    case M_RESET:    gba_save_battery(g, cfg.rompath); gba_reset(g); g_paused = 0; break;
    case M_LOADSTATE: { char p[600]; state_path(p,sizeof p);
                        if (gba_load_state(g,p) != 0) msgbox("Load State", "No savestate for this slot.");
                        break; }
    case M_SAVESTATE:{ char p[600]; state_path(p,sizeof p); gba_save_state(g,p); break; }
    case M_EXIT:     g_quit = 1; PostMessage(g_hwnd, WM_CLOSE, 0, 0); break;
    case M_ZOOM1: case M_ZOOM2: case M_ZOOM3: case M_ZOOM4:
        cfg.zoom = id-M_ZOOM1+1; cfg.scalemode = 0;
        resize_for_zoom();
        break;
    case M_FLASHID:  cfg.flashid = (cfg.flashid+1)%3; break;
    case M_SCANLINE: cfg.scanline = !cfg.scanline; break;
    case M_FIT:      cfg.scalemode = (cfg.scalemode==1)?0:1; break;
    case M_FULLSCREEN: toggle_fullscreen(); cfg.scalemode = 2; break;
    case M_SKIP0: case M_SKIP1: case M_SKIP2: case M_SKIP3: case M_SKIP4: case M_SKIP5:
        cfg.frameskip = id-M_SKIP0; g->frameskip = cfg.frameskip; break;
    case M_AUTOSKIP: cfg.autoframeskip = !cfg.autoframeskip; break;
    case M_SMOOTH:   cfg.smooth = !cfg.smooth; break;
    case M_THROTTLE: cfg.autothrottle = !cfg.autothrottle; break;
    case M_SHOWFPS:  cfg.showfps = !cfg.showfps; break;
    case M_SHOWFPSPCT: cfg.showfps_pct = !cfg.showfps_pct; break;
    case M_SOUND:
        cfg.sound_enable = !cfg.sound_enable;
        if (cfg.sound_enable) audio_open(); else audio_close();
        break;
    case M_DSOUNDA:  cfg.dsound_a = !cfg.dsound_a; break;
    case M_DSOUNDB:  cfg.dsound_b = !cfg.dsound_b; break;
    case M_GBCSOUND: cfg.gbc_sound = !cfg.gbc_sound; break;
    case M_REVSTEREO: cfg.reverse_stereo = !cfg.reverse_stereo; break;
    case M_VOL0: case M_VOL25: case M_VOL50: case M_VOL75:
    case M_VOL100: case M_VOL150: case M_VOL200:
        vol_set(vol_pct_from_id(id)); break;
    case M_SE_SDL: case M_SE_OPENAL: case M_SE_DSOUND:
        cfg.sound_engine = id - M_SE_SDL;
        if (cfg.sound_enable) audio_reopen();
        break;
    case M_SELBIOS:  gui_native_open_bios(); break;
    case M_BIOSEN:
        cfg.biosenable = !cfg.biosenable; g->bios_enabled = cfg.biosenable;
        if (g->rom_size) gba_reset(g);
        break;
    case M_BIOSBOOT:
        cfg.biosfastboot = !cfg.biosfastboot; g->bios_fastboot = cfg.biosfastboot;
        if (g->rom_size) gba_reset(g);
        break;
    case M_CONTROLS: reset_keys(); break;
    case M_RESETJOY: reset_joystick(); break;
    case M_INPUTCFG: gui_native_input_config(); break;
    case M_SKIPINTROS:
        cfg.skipintros = !cfg.skipintros; g->skip_intros = cfg.skipintros;
        if (g->rom_size) gba_reset(g);
        break;
    case M_HISTORY:  show_history(); break;
    case M_CMDLINE:
        msgbox("BoycottAdvance Command Line Options",
            "Usage: boycottadvance-reborn [options] [romfile]\n\n"
            "-help        Display this help\n-autosave    Save INI file on exit\n"
            "-sound       Enable sound\n-bios        Enable BIOS\n-fastboot    Skip BIOS boot");
        break;
    case M_ABOUT:    show_about(); break;
    case M_VB_AUTO: case M_VB_SOFT: case M_VB_GL: case M_VB_VK: case M_VB_GDI: case M_VB_D3D: {
        static const int map[6] = { VID_GDI, VID_GDI, VID_GDI, VID_GDI,
                                    VID_GDI, VID_DIRECT3D };
        cfg.video_backend = map[id - M_VB_AUTO];
        break; }
    default:
        if (id >= M_LOADSLOT0 && id <= M_LOADSLOT_LAST) {
            int s = id - M_LOADSLOT0;
            cfg.state_slot = s;
            state_load_slot(s);
        } else if (id >= M_SAVESLOT0 && id <= M_SAVESLOT_LAST) {
            int s = id - M_SAVESLOT0;
            cfg.state_slot = s;
            state_save_slot(s);
        } else if (id >= M_KEY0 && id <= M_KEY0_END) capture_key(id - M_KEY0);
        else if (id >= M_JOY0 && id <= M_JOY0_END) capture_joy(id - M_JOY0);
        break;
    }
    gui_native_sync();
}
static int item_checked(int id) {
    switch (id) {
    case M_AUTORUN: return cfg.autorun; case M_SCANLINE: return cfg.scanline;
    case M_FIT: return cfg.scalemode==1; case M_AUTOSKIP: return cfg.autoframeskip;
    case M_SMOOTH: return cfg.smooth; case M_THROTTLE: return cfg.autothrottle;
    case M_SHOWFPS: return cfg.showfps; case M_SHOWFPSPCT: return cfg.showfps_pct;
    case M_SOUND: return cfg.sound_enable; case M_DSOUNDA: return cfg.dsound_a;
    case M_DSOUNDB: return cfg.dsound_b; case M_GBCSOUND: return cfg.gbc_sound;
    case M_REVSTEREO: return cfg.reverse_stereo; case M_BIOSEN: return cfg.biosenable;
    case M_BIOSBOOT: return cfg.biosfastboot; case M_SKIPINTROS: return cfg.skipintros;
    default:
        if (id>=M_SE_SDL && id<=M_SE_DSOUND) return cfg.sound_engine==id-M_SE_SDL;
        if (id>=M_ZOOM1 && id<=M_ZOOM4) return cfg.zoom==id-M_ZOOM1+1;
        if (id>=M_SKIP0 && id<=M_SKIP5) return cfg.frameskip==id-M_SKIP0;
        if (id>=M_VOL0 && id<=M_VOL200) return cfg.vol_pct==vol_pct_from_id(id);
        if (id>=M_VB_AUTO && id<=M_VB_D3D) {
            static const int map[6] = { VID_GDI, VID_GDI, VID_GDI, VID_GDI,
                                        VID_GDI, VID_DIRECT3D };
            return cfg.video_backend == map[id-M_VB_AUTO];
        }
        return 0;
    }
}

/* ------------------------------------------------------------------ wndproc */
static LRESULT CALLBACK wnd_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE:
        break;
    case WM_SIZE:
        g_client_w = LOWORD(lp);
        g_client_h = HIWORD(lp);
        if (g_client_w < 1) g_client_w = 1;
        if (g_client_h < 1) g_client_h = 1;
        break;
    case WM_GETMINMAXINFO: {
        /* Keep the client area at least 1x so the picture is never cropped
         * to nothing when the user drags the frame, and so a restore after
         * maximize returns to a usable size. */
        MINMAXINFO *mm = (MINMAXINFO *)lp;
        RECT r = { 0, 0, SCREEN_W, SCREEN_H };
        AdjustWindowRectEx(&r, (DWORD)GetWindowLongPtrA(h, GWL_STYLE), TRUE,
                           (DWORD)GetWindowLongPtrA(h, GWL_EXSTYLE));
        mm->ptMinTrackSize.x = r.right - r.left;
        mm->ptMinTrackSize.y = r.bottom - r.top;
        return 0;
    }
    case WM_SYSKEYDOWN: {
        /* Con Alt pulsado Windows manda WM_SYSKEYDOWN, no WM_KEYDOWN: sin
           esto Alt+F9 se quedaba en el menu de sistema y no hacia nada. */
        int vk = (int)wp;
        if (vk == VK_F9) { InterlockedExchange(&retro_req, 1); return 0; }
        break;                  /* el resto (Alt+F4, ...) al DefWindowProc */
    }
    case WM_KEYDOWN: {
        int vk = (int)wp;
        if (key_capture >= 0) { on_key_assign(vk); return 0; }
        /* Ctrl+F9: la misma retro-captura sin Alt (mas comodo de pulsar). */
        if (vk == VK_F9 && (GetKeyState(VK_CONTROL) & 0x8000)) {
            InterlockedExchange(&retro_req, 1);
            return 0;
        }
        /* Ctrl+1 / Ctrl+2: silenciar PSG / Direct Sound para localizar de oido
           cual de los dos generadores hace un ruido.  Ctrl+0 restaura. */
        if (GetKeyState(VK_CONTROL) & 0x8000) {
            int m = apu_get_dbg_mute();
            if (vk == '1') { apu_set_dbg_mute(m ^ 1); MessageBeep(MB_ICONASTERISK); return 0; }
            if (vk == '2') { apu_set_dbg_mute(m ^ 2); MessageBeep(MB_ICONASTERISK); return 0; }
            if (vk == '0') { apu_set_dbg_mute(0); MessageBeep(MB_ICONASTERISK); return 0; }
            if (vk == '3') { apu_set_dbg_ds_hold(!apu_get_dbg_ds_hold()); MessageBeep(MB_ICONASTERISK); return 0; }
            if (vk == '4') { apu_set_dbg_ds_half(!apu_get_dbg_ds_half()); MessageBeep(MB_ICONASTERISK); return 0; }
            if (vk == '5') { apu_set_dbg_mute(m ^ 4); MessageBeep(MB_ICONASTERISK); return 0; }
            if (vk == '6') { apu_set_dbg_mute(m ^ 8); MessageBeep(MB_ICONASTERISK); return 0; }
        }
        /* F1-F9 load a save-state slot, Shift+F1-F9 save into it.  These take
           priority over the old single-key actions (About / screenshot /
           history), which move to Alt and F12 respectively. */
        if (vk >= VK_F1 && vk <= VK_F9) {
            int slot = vk - VK_F1;
            int shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
            cfg.state_slot = slot;
            if (shift) state_save_slot(slot);
            else       state_load_slot(slot);
            save_cfg();
            return 0;
        }
        switch (vk) {
        case VK_ESCAPE: g_quit = 1; PostMessage(h, WM_CLOSE, 0, 0); break;
        case VK_F10: save_screenshot(); break;
        case VK_F12: show_about(); break;
        case 'P':   g_paused = !g_paused; break;
        case VK_F11: toggle_fullscreen(); break;
        default: break;
        }
        return 0;
    }
    case WM_UNINITMENUPOPUP:
    case WM_EXITMENULOOP:
        /* The menu bar is non-client: after a popup closes, Windows does not
           always repaint it on its own and the labels stay blank until the
           cursor hovers one. */
        RedrawWindow(h, NULL, NULL, RDW_FRAME | RDW_INVALIDATE);
        break;
    case WM_NCPAINT:
    case WM_NCACTIVATE: {
        LRESULT r = DefWindowProcW(h, msg, wp, lp);
        caption_paint(h);
        return r;
    }
    case WM_ERASEBKGND:
        /* The presenter paints the whole client area every frame (GDI
           StretchDIBits / D3D Clear+quad), so erasing here would only flash
           the background brush through. Claim it as handled. */
        return 1;
    case WM_MOUSEWHEEL:
        break;
    case WM_DESTROY:
        PostQuitMessage(0);
        break;
    default:
        break;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

/* ------------------------------------------------------------------ compose */
static void compose_frame(FB *fb, float fps) {
    fb_fill(fb, 0xFF000000);
    int aw = fb->w, ah = fb->h;
    /* The picture always follows the client area, so resizing, maximizing and
     * fullscreen all scale it. "Stretch Fit To Screen" fills the area exactly;
     * by default the factor snaps to a whole multiple to keep pixels crisp. */
    double s = fb_fit_scale(aw, ah, cfg.scalemode != 1);
    int dstw = (int)(SCREEN_W * s), dsth = (int)(SCREEN_H * s);
    if (dstw < 1) dstw = 1;
    if (dsth < 1) dsth = 1;
    int dstx = (aw - dstw) / 2, dsty = (ah - dsth) / 2;
    fb_blit_frame(fb, dstx, dsty, dstw, dsth, g->ppu.frame, cfg.scanline);

    if (cfg.showfps) {
        char t[64];
        if (cfg.showfps_pct) snprintf(t,sizeof t,"%d%%",(int)(fps*100.0/59.7275));
        else snprintf(t,sizeof t,"%.0f fps",fps);
        fb_text(fb, fb->w-(int)strlen(t)*8-6, 4, t, 0xFFFFFF00);
    }
}

/* ------------------------------------------------------------------ utils */
uint32_t get_ticks_us(void) {
    return (uint32_t)(GetTickCount64() * 1000);
}
void sleep_ms(int ms) { Sleep((DWORD)ms); }

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmdline, int show) {
    (void)prev; (void)cmdline; (void)show;
    g_inst = inst;

    cfg_load_best();
    apu_set_volume(cfg.vol_pct);
    apu_set_headroom(cfg.mix_headroom);
    const char *rom_arg = NULL;
    {
        LPWSTR w = GetCommandLineW();
        int argc = 0; LPWSTR *argv = CommandLineToArgvW(w, &argc);
        static char romarg[512]; romarg[0] = 0;
        static char exp_dir[512], exp_pngs[128];
        int exp_frames = 0; double exp_wav = 0; int do_export = 0;
        for (int i = 1; i < argc; i++) {
            if (argv[i][0] == L'-') {
                if (!_wcsicmp(argv[i], L"-sound")) cfg.sound_enable = 1;
                else if (!_wcsicmp(argv[i], L"-bios")) cfg.biosenable = 1;
                else if (!_wcsicmp(argv[i], L"-fastboot")) cfg.biosfastboot = 1;
                else if (!_wcsicmp(argv[i], L"-export") && i + 4 < argc) {
                    WideCharToMultiByte(CP_UTF8, 0, argv[++i], -1, exp_dir, sizeof exp_dir, NULL, NULL);
                    exp_frames = _wtoi(argv[++i]);
                    WideCharToMultiByte(CP_UTF8, 0, argv[++i], -1, exp_pngs, sizeof exp_pngs, NULL, NULL);
                    exp_wav = _wtof(argv[++i]);
                    do_export = 1;
                }
            } else {
                WideCharToMultiByte(CP_UTF8, 0, argv[i], -1, romarg, sizeof romarg, NULL, NULL);
                rom_arg = romarg;
            }
        }
        LocalFree(argv);

        if (do_export) {
            int pngs[32], npng = 0;
            const char *p = exp_pngs;
            while (*p && npng < 32) {
                char *end; long v = strtol(p, &end, 10);
                if (end == p) break;
                pngs[npng++] = (int)v;
                p = (*end == ',') ? end + 1 : end;
            }
            if (!rom_arg) return 2;
            char biospath[MAX_PATH];
            resolve_asset("gba_bios.bin", biospath, sizeof biospath);
            const char *bios = GetFileAttributesA(biospath) != INVALID_FILE_ATTRIBUTES ? biospath : NULL;
            return export_run(rom_arg, bios, exp_dir, exp_frames, pngs, npng, exp_wav);
        }
    }

    g = (GBA *)calloc(1, sizeof(GBA));
    if (!g) { MessageBoxA(NULL, "Not enough memory for the emulator core.", GBA_NAME, MB_OK|MB_ICONERROR); return 1; }
    gba_init(g);
    { char biospath[MAX_PATH]; resolve_asset("gba_bios.bin", biospath, sizeof biospath);
      gba_load_bios(g, biospath); }
    g->bios_enabled = cfg.biosenable; g->bios_fastboot = cfg.biosfastboot;
    g->skip_intros = cfg.skipintros;
    g->frameskip = cfg.frameskip;
    if (rom_arg) load_rom(rom_arg);

    WNDCLASSEXW wc; memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = inst;
    wc.hIcon = LoadIconA(inst, (LPCSTR)1);  /* icon.res supplies resource 1 */
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    /* No background brush: every frame is fully painted by the presenter, so
       letting Windows erase the client first would flash the black brush
       through on resize/expose (flicker). WM_ERASEBKGND is answered below. */
    wc.hbrBackground = NULL;
    wc.lpszClassName = L"BoycottAdvanceReborn";
    RegisterClassExW(&wc);

    {
        wchar_t wtitle[128];
        widen_ascii(GBA_TITLE, wtitle, 128);
        RECT r = { 0, 0, SCREEN_W * cfg.zoom, SCREEN_H * cfg.zoom };
        AdjustWindowRectEx(&r, WS_OVERLAPPEDWINDOW, TRUE, 0);
        g_hwnd = CreateWindowExW(0, wc.lpszClassName, wtitle,
            WS_OVERLAPPEDWINDOW,
            CW_USEDEFAULT, CW_USEDEFAULT,
            r.right - r.left, r.bottom - r.top,
            NULL, NULL, inst, NULL);
    }
    if (!g_hwnd) { MessageBoxA(NULL, "Cannot create window.", GBA_NAME, MB_OK|MB_ICONERROR); free(g); return 1; }
    update_title(0.0f);          /* the ROM may have been loaded before this */

    SetWindowLongPtrA(g_hwnd, GWLP_USERDATA, 0);

    /* Native menu bar (gui.c). */
    GuiCallbacks cb = { gui_cb_action, gui_cb_checked, gui_cb_loadrom,
                        gui_cb_setbios, gui_cb_pause, gui_cb_resume,
                        gui_cb_keyname, gui_cb_joyname,
                        gui_cb_keyget, gui_cb_keyset, gui_cb_joyget, gui_cb_joyset,
                        slot_text };
    gui_native_init((void *)g_hwnd, gba_icon_argb, GBA_ICON_W, GBA_ICON_H, &cb);

    ShowWindow(g_hwnd, SW_SHOW);
    UpdateWindow(g_hwnd);
    g_client_w = SCREEN_W*cfg.zoom; g_client_h = SCREEN_H*cfg.zoom;

    if (cfg.sound_enable) audio_open();
    apu_open();

    Video *video = NULL;
    FB  fb;
    int fb_w = 0, fb_h = 0;
    int want_backend = cfg.video_backend;

    timeBeginPeriod(1);
    LARGE_INTEGER freq, t_frame, t1, t_fps; QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t_frame); QueryPerformanceCounter(&t_fps);
    int framecount = 0;
    float fps = 0;
    int skipc = 0;
    double last_frame_ms = 0;

    int running = 1;
    MSG msg;
    while (running) {
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (msg.message == WM_QUIT) running = 0;
        }
        if (g_quit) break;

        poll_joy_capture();
        poll_volume_keys();

        /* Run one frame.  When sound is on, pace by the ring-buffer level:
           let the audio device drain what is queued before producing more, so
           the ring never overflows (dropped samples) or runs dry (repeated
           last sample) - both are audible as crackle.  A time-based sleep
           alone is too coarse (Sleep(1) granularity) and drifts. */
        if (!g_paused && g->rom_size > 0) {
            if (cfg.autothrottle && !ff_hold() && cfg.sound_enable && g_audio_active) {
                /* Objetivo de llenado: con 2048 muestras (46 ms) el ring bajaba
                 * a menos del fragmento del dispositivo (1024) cada pocos
                 * segundos, y cada vez que pasa se sostiene la ultima muestra:
                 * eso son chasquidos.  Con 70 ms hay margen para el jitter del
                 * planificador sin subir la latencia de forma molesta. */
                uint32_t t0 = GetTickCount();
                int target = cfg.audio_buf_ms * AUDIO_FREQ / 1000;
                while (apu_available() > target && GetTickCount() - t0 < 50) Sleep(1);
            }
            gba_update_keypad(g, key_state());
            gba_run_frame(g);
        }

        /* Frame skip: the CPU/PPU/APU above always run (skipping them would
           break audio and timers); only compose+present, the expensive blit,
           is skipped.  Auto raises the target when the previous frame missed
           60 Hz, as VBA-M "Frame Skip: Automatic" does. */
        int show_frame = 1;
        if (!g_paused && g->rom_size > 0 && (cfg.frameskip > 0 || cfg.autoframeskip)) {
            int target = cfg.frameskip;
            if (cfg.autoframeskip && last_frame_ms > GBA_FRAME_MS && target < 5) target++;
            if (++skipc <= target) show_frame = 0; else skipc = 0;
        }

        if (show_frame) {
        /* Recreate the framebuffer and presenter on demand. */
        RECT rc; GetClientRect(g_hwnd, &rc);
        int cw = rc.right - rc.left, ch = rc.bottom - rc.top;
        if (cw < 1) cw = 1;
        if (ch < 1) ch = 1;
        if (fb_w != cw || fb_h != ch) {
            if (fb_w) fb_free(&fb);
            fb_init(&fb, cw, ch);
            fb_w = cw; fb_h = ch;
        }
        if (want_backend != cfg.video_backend || !video) {
            if (video) vid_shutdown(video);
            video = vid_init((void *)g_hwnd, (VidBackend)cfg.video_backend);
            want_backend = cfg.video_backend;
        }

        compose_frame(&fb, fps);
        vid_present(video, fb.px, fb.w, fb.h);
        }

        /* FPS counting + frame throttle.  The GBA runs 59.7275 Hz, i.e.
         * 16.7427 ms per frame.  The counter must be re-read *after* the
         * Sleep, otherwise the sleep time is not attributed to this frame
         * and the loop skips every other delay (~150% speed). */
        QueryPerformanceCounter(&t1);
        framecount++;
        double dt = (double)(t1.QuadPart - t_fps.QuadPart) / (double)freq.QuadPart;
        if (dt >= 0.5) {
            fps = framecount / (float)dt; framecount = 0; t_fps = t1;
            update_title(fps);
            audio_diag_log(fps);
        }
        double frame_ms = (double)(t1.QuadPart - t_frame.QuadPart) * 1000.0 / (double)freq.QuadPart;
        last_frame_ms = frame_ms;
        if (cfg.autothrottle && !ff_hold() && !g_paused && g->rom_size > 0 && frame_ms < GBA_FRAME_MS) {
            /* Wall-clock ceiling on top of the audio pacing (a device that
             * drains faster than real time would run the game far too fast). */
            frame_wait(GBA_FRAME_MS - frame_ms);
            QueryPerformanceCounter(&t1);
        }
        t_frame = t1;
    }

    gba_save_battery(g, cfg.rompath);
    timeEndPeriod(1);
    apu_close();
    audio_close();
    if (video) vid_shutdown(video);
    if (fb_w) fb_free(&fb);
    save_cfg();
    gui_native_shutdown();
    free(g);
    return 0;
}

#endif /* _WIN32 */