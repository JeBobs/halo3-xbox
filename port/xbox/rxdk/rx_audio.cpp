/*
 * RX_AUDIO.CPP
 *
 * The sound chip's voices (the MCPX's voice processor, through DirectSound).
 *
 * Every sound the game plays has a voice of the chip: the chip decodes its
 * ADPCM, resamples it, sets its volume and mixes it. The processor only
 * hands over blocks (64 frames, 36 bytes a channel) as the game's sound
 * system gets to them (xaudio_engine.cpp xs_play).
 *
 * The voices are made once and never stop: each loops over a ring of its
 * own, 56 blocks, and an idle one plays zeroes with its volume off. So no
 * sound starts, stops or maps a buffer (that wore the driver's tables out in
 * Sunder), and nothing waits for the chip. In a ring, from the chip's place
 * on: `queued` blocks that were put and are not played yet, then zeroes to
 * where the chip was at the last look. What it has played is zeroed again,
 * so a voice nobody feeds goes silent by itself.
 *
 * One voice more, silent at 48 kHz, is the clock: the engine's frames run by
 * what the chip has played, so the two do not drift apart.
 */
#include <xboxkrnl/xboxkrnl.h>
#include <dsound.h>

#include <stdio.h>
#include <string.h>

#include "nx.h"
#include "xbox_sound.h"

extern "C" {

enum {
    BLOCK_FRAMES = 64,
    BLOCK_BYTES  = 36,          /* a channel's */
    RING_BLOCKS  = 56,          /* 0.16 s at 22050 Hz; a mono voice's ring is half a page, a stereo one's a page */
    MAX_VOICES   = 45,
    LEAD_MS      = 45,          /* a sound's first block goes this far ahead of the chip: what a late wake may take */
    FRAME        = 256,         /* the engine's frame, at 48 kHz */
    MOST_FRAMES  = 8,           /* run at one wake at most: after a stall the rest is dropped, not run in a burst */
    NUDGE        = 24,          /* 1/4096 octaves (7 cents): what brings a voice's queue back to its lead */
};

struct chip_voice {
    LPDIRECTSOUNDBUFFER buffer;
    unsigned char *ring;
    long channels, play, write, queued, lead;
    long average;               /* of `queued` after the feeds, in 1/16 blocks */
    long pitch, nudge;
    long volume[2];
    int taken, ending;
};

static LPDIRECTSOUND8 g_dsound = NULL;
static struct chip_voice g_voices[MAX_VOICES];
static int g_voice_count = 0;   /* the last one is the clock */
static void (*g_tick)(void) = NULL;
static struct nx_sound_account g_account;

static unsigned long long read_tsc(void)
{
    unsigned long lo, hi;
    __asm__ __volatile__("rdtsc" : "=a"(lo), "=d"(hi));
    return ((unsigned long long)hi << 32) | lo;
}

static long voice_place(const struct chip_voice *v)
{
    DWORD play = 0;

    if (FAILED(v->buffer->GetCurrentPosition(&play, NULL)))
        return v->play;
    return (long)(play / (BLOCK_BYTES * v->channels)) % RING_BLOCKS;
}

static void voice_volumes(struct chip_voice *v, long left, long right)
{
    DSMIXBINVOLUMEPAIR pairs[2] = { { DSMIXBIN_FRONT_LEFT, left }, { DSMIXBIN_FRONT_RIGHT, right } };
    DSMIXBINS bins = { 2, pairs };

    if (v->volume[0] == left && v->volume[1] == right)
        return;
    v->volume[0] = left;
    v->volume[1] = right;
    v->buffer->SetMixBinVolumes(&bins);
}

/* where the chip is in each voice's ring: what it has played is zeroed and leaves the queue */
static void voices_look(void)
{
    DSOUTPUTLEVELS levels;
    int i, busy = 0;

    /* (the chip keeps the loudest sample of its last 5 ms only) */
    memset(&levels, 0, sizeof(levels));
    g_dsound->GetOutputLevels(&levels, TRUE);
    if (levels.dwAnalogLeftTotalPeak > g_account.peak[0])
        g_account.peak[0] = levels.dwAnalogLeftTotalPeak;
    if (levels.dwAnalogRightTotalPeak > g_account.peak[1])
        g_account.peak[1] = levels.dwAnalogRightTotalPeak;

    for (i = 0; i < g_voice_count - 1; i++)
    {
        struct chip_voice *v = &g_voices[i];
        const long bytes = BLOCK_BYTES * v->channels;
        long place, moved;

        if (!v->taken)
            continue;
        busy++;
        place = voice_place(v);
        moved = (place - v->play + RING_BLOCKS) % RING_BLOCKS;
        v->average += v->queued - v->average / 16;
        for (; v->play != place; v->play = (v->play + 1) % RING_BLOCKS)
            memset(v->ring + v->play * bytes, 0, bytes);
        if (moved > v->queued)
        {
            if (v->queued > 0 && !v->ending)
                g_account.late++;
            v->queued = 0;
        }
        else
            v->queued -= moved;
        if (v->ending && !v->queued)
            nx_voice_drop(i);
        else if (v->average > (v->lead + 3) * 16)
            v->nudge = NUDGE;
        else if (v->average < (v->lead - 3) * 16)
            v->nudge = -NUDGE;
        else if (v->average / 16 == v->lead)
            v->nudge = 0;
    }
    if ((unsigned long)busy > g_account.busy_most)
        g_account.busy_most = busy;
}

static DWORD WINAPI audio_thread(LPVOID param)
{
    struct chip_voice *clock = &g_voices[g_voice_count - 1];
    long due = 0;

    (void)param;
    for (;;)
    {
        const long place = voice_place(clock);
        const unsigned long long start = read_tsc();

        due += (place - clock->play + RING_BLOCKS) % RING_BLOCKS * BLOCK_FRAMES;
        clock->play = place;
        if (due > MOST_FRAMES * FRAME)
            due = MOST_FRAMES * FRAME;
        voices_look();
        for (; due >= FRAME; due -= FRAME)
        {
            g_tick();
            g_account.frames++;
        }
        DirectSoundDoWork();
        g_account.cycles += read_tsc() - start;
        Sleep(5);
    }
}

/* ---------- a voice (called from the tick, or with the engine's lock held) */

int nx_voice_take(int channels, unsigned long rate)
{
    int i;

    for (i = 0; i < g_voice_count - 1; i++)
    {
        struct chip_voice *v = &g_voices[i];

        if (v->taken || v->channels != channels)
            continue;
        v->play = voice_place(v);
        v->queued = 0;
        v->lead = (long)(rate * LEAD_MS / 1000 / BLOCK_FRAMES) + 1;
        if (v->lead > RING_BLOCKS / 2)
            v->lead = RING_BLOCKS / 2;
        v->average = v->lead * 16;
        v->nudge = 0;
        v->ending = 0;
        v->taken = 1;
        return i;
    }
    g_account.refused++;
    return -1;
}

int nx_voice_channels(int voice)
{
    return (int)g_voices[voice].channels;
}

void nx_voice_put(int voice, const unsigned char *block)
{
    struct chip_voice *v = &g_voices[voice];
    unsigned char *to;

    if (!v->queued)
    {
        /* its first block, or the first after it ran dry */
        v->queued = v->lead;
        v->write = (v->play + v->lead) % RING_BLOCKS;
        v->average = v->lead * 16;
    }
    if (v->queued >= RING_BLOCKS - 2)
    {
        g_account.dropped++;
        return;
    }
    to = v->ring + v->write * BLOCK_BYTES * v->channels;
    if (block && v->channels == 1)
        memcpy(to, block, BLOCK_BYTES);
    else if (block)
    {
        /* the bank keeps a stereo block's channels apart; the chip wants them word by word */
        int i;

        for (i = 0; i < BLOCK_BYTES / 4; i++)
        {
            ((unsigned long *)to)[i * 2] = ((const unsigned long *)block)[i];
            ((unsigned long *)to)[i * 2 + 1] = ((const unsigned long *)block)[i + BLOCK_BYTES / 4];
        }
    }
    v->write = (v->write + 1) % RING_BLOCKS;
    v->queued++;
}

void nx_voice_set(int voice, long pitch, long left, long right)
{
    struct chip_voice *v = &g_voices[voice];

    pitch += v->nudge;
    if (pitch > DSBPITCH_MAX)
        pitch = DSBPITCH_MAX;
    if (pitch < DSBPITCH_MIN)
        pitch = DSBPITCH_MIN;
    if (pitch != v->pitch)
        v->buffer->SetPitch(v->pitch = pitch);
    voice_volumes(v, left, right);
}

void nx_voice_end(int voice)
{
    g_voices[voice].ending = 1;
}

void nx_voice_drop(int voice)
{
    struct chip_voice *v = &g_voices[voice];

    voice_volumes(v, DSBVOLUME_MIN, DSBVOLUME_MIN);
    memset(v->ring, 0, RING_BLOCKS * BLOCK_BYTES * v->channels);
    v->queued = 0;
    v->taken = 0;
}

/* ---------- the start */

/*
 * The chip's command queue, run empty before DirectSound asks anything of it.
 *
 * Known: about 1 start in 20 froze the console inside DirectSoundCreate (the log's last marker). That call lets the
 * chip's front end run with its interrupt still off, and then waits without an end for room in the queue
 * (SetupVoiceProcessor). Likely, not yet seen in a log: a command the last title left there traps (a voice gone idle
 * does), nobody answers, and the queue never empties. So the front end runs here first, for 20 ms at the most, and a
 * trap is answered as DirectSound's own HandleFETrap does: halted, then on. What old commands write goes to `scratch`
 * (68 KB: voices, notifiers, page tables), not to where the last title had them. Everything set here DirectSound sets
 * again. The registers' names are xemu's (hw/xbox/mcpx/apu/apu_regs.h). 0: the chip does not answer; better no sound.
 */
static int chip_queue_empties(void *scratch)
{
    enum { ISTS = 0x1000, IEN = 0x1004, FECTL = 0x1100, FENADDR = 0x115C, FEDECMETH = 0x1300, FEDECPARAM = 0x1304,
        FETFORCE1 = 0x1504, FEPRIV = 0x1510, SECTL = 0x2000, VPVADDR = 0x202C, VPSGEADDR = 0x2030, PIO_FREE = 0x20010, PIO_SIZE = 0x80 };
#define APU(at) (*(volatile unsigned long *)(0xFE800000UL + (at)))
    const unsigned long ists = APU(ISTS), fectl = APU(FECTL), sectl = APU(SECTL), method = APU(FEDECMETH),
        param = APU(FEDECPARAM), room = APU(PIO_FREE), physical = (unsigned long)MmGetPhysicalAddress(scratch);
    char line[280];
    int us, traps = 0, quiet = 0;

    APU(IEN) &= ~1UL;
    APU(FEPRIV) |= 1;
    APU(FECTL) = (APU(FECTL) & ~0x60UL) | 0x80;     /* halted */
    APU(SECTL) &= ~0x18UL;                          /* no voices run */
    APU(FETFORCE1) = 0;                             /* an idle voice traps no more */
    APU(VPVADDR) = physical;
    APU(FENADDR) = physical + 0x8000;
    APU(VPSGEADDR) = physical + 0xD000;             /* 2048 entries of 8 bytes */
    APU(FEPRIV) &= ~1UL;
    APU(FECTL) = (APU(FECTL) & ~0xE0UL) | 0x1007;   /* on */
    APU(SECTL) |= 7;
    for (us = 0; us < 20000 && quiet < 10; us += 10)
    {
        KeStallExecutionProcessor(10);
        if (APU(FECTL) & 0xE0)
        {
            traps++;
            quiet = 0;
            APU(ISTS) = 0xFFFFFFFFUL;
            APU(FECTL) = (APU(FECTL) & ~0x60UL) | 0x80;
            APU(FECTL) &= ~0xE0UL;
        }
        else
            quiet = (APU(PIO_FREE) & ~3UL) >= PIO_SIZE ? quiet + 1 : 0;
    }
    snprintf(line, sizeof(line), "halo3-xbox: sound: the chip as the last title left it: queue %lu of %d free, front end %08lx, "
        "interrupts %08lx, setup engine %08lx, last command %05lx (%08lx); %s after %d us, %d traps\n", room & ~3UL, PIO_SIZE,
        fectl, ists, sectl, method, param, quiet >= 10 ? "empty" : "NOT EMPTY", us, traps);
    nx_print(line);
    APU(FECTL) = (APU(FECTL) & ~0x60UL) | 0x80;
    return quiet >= 10;
#undef APU
}

int nx_sound_start(void (*tick)(void), int small)
{
    /* (the engine has at most 24 and 12 at once; one that ended keeps its chip voice until its last block is played) */
    const int mono = small ? 28 : 32, stereo = 12, count = mono + stereo + 1;
    const unsigned long bytes = (stereo * 2 + mono + 1 + 1) / 2 * 4096UL;
    unsigned char *memory;
    char line[200];
    DSCAPS caps;
    HRESULT hr;
    int i;

    /* (the voices' rings, here first the scratch; the markers go to the disk: a freeze's log names the call) */
    memory = (unsigned char *)MmAllocateContiguousMemoryEx(bytes, 0, 0x03FFFFFF, 4096, PAGE_READWRITE);
    if (!memory)
        return 0;
    memset(memory, 0, bytes);
    nx_log_breadcrumb("sound: the chip's queue");
    if (!chip_queue_empties(memory))
    {
        MmFreeContiguousMemory(memory);
        return 0;
    }
    memset(memory, 0, bytes);
    nx_log_breadcrumb("sound: starting the chip");
    hr = DirectSoundCreate(NULL, &g_dsound, NULL);
    if (FAILED(hr) || !g_dsound)
    {
        snprintf(line, sizeof(line), "halo3-xbox: sound: DirectSoundCreate failed (%08lx)\n", (unsigned long)hr);
        nx_print(line);
        MmFreeContiguousMemory(memory);
        return 0;
    }
    nx_log_breadcrumb("sound: the chip is up; its voices");
    /* (no 6 dB off each voice in the mix: xaudio_engine.cpp xs_decibels leaves the room) */
    g_dsound->SetMixBinHeadroom(DSMIXBIN_FRONT_LEFT, 0);
    g_dsound->SetMixBinHeadroom(DSMIXBIN_FRONT_RIGHT, 0);
    for (i = 0; i < count; i++)
    {
        struct chip_voice *v = &g_voices[i];
        DSMIXBINVOLUMEPAIR pairs[2] = { { DSMIXBIN_FRONT_LEFT, DSBVOLUME_MIN }, { DSMIXBIN_FRONT_RIGHT, DSBVOLUME_MIN } };
        DSMIXBINS bins = { 2, pairs };
        XBOXADPCMWAVEFORMAT format;
        DSBUFFERDESC desc;

        v->channels = i < stereo ? 2 : 1;
        v->ring = memory + (i < stereo ? i * 4096UL : stereo * 4096UL + (i - stereo) * 2048UL);
        XAudioCreateAdpcmFormat((WORD)v->channels, 48000, &format);
        memset(&desc, 0, sizeof(desc));
        desc.dwSize = sizeof(desc);
        desc.lpwfxFormat = &format.wfx;
        desc.lpMixBins = &bins;
        hr = g_dsound->CreateSoundBuffer(&desc, &v->buffer, NULL);
        if (FAILED(hr))
            break;
        v->volume[0] = v->volume[1] = DSBVOLUME_MIN;
        v->buffer->SetHeadroom(0);
        v->buffer->SetBufferData(v->ring, RING_BLOCKS * BLOCK_BYTES * v->channels);
        v->buffer->SetMixBinVolumes(&bins);
        hr = v->buffer->Play(0, 0, DSBPLAY_LOOPING);
        if (FAILED(hr))
            break;
    }
    if (i < count)
    {
        snprintf(line, sizeof(line), "halo3-xbox: sound: voice %d of %d failed (%08lx, %lu KB for the rings)\n", i, count,
            (unsigned long)hr, bytes / 1024);
        nx_print(line);
        g_dsound->Release();
        MmFreeContiguousMemory(memory);
        return 0;
    }
    g_voice_count = count;
    g_voices[count - 1].play = voice_place(&g_voices[count - 1]);
    g_tick = tick;
    g_account.bytes = bytes;
    {
        HANDLE thread = CreateThread(NULL, 24 * 1024, audio_thread, NULL, 0, NULL);

        if (!thread)
            return 0;
        SetThreadPriority(thread, THREAD_PRIORITY_HIGHEST);
    }
    memset(&caps, 0, sizeof(caps));
    g_dsound->GetCaps(&caps);
    snprintf(line, sizeof(line), "halo3-xbox: sound: %d mono and %d stereo voices of the sound chip, %lu KB of rings; "
        "DirectSound has %lu KB, %lu voices and %lu pages left\n", mono, stereo, bytes / 1024,
        caps.dwMemoryAllocated / 1024, caps.dwFree2DBuffers, caps.dwFreeBufferSGEs);
    nx_print(line);
    return 1;
}

void nx_sound_account(struct nx_sound_account *account)
{
    *account = g_account;
    g_account.busy_most = g_account.peak[0] = g_account.peak[1] = 0;
}

} /* extern "C" */
