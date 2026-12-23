/*
 * RX_AUDIO.CPP
 *
 * RXDK DirectSound backend (replaces nx_audio.c + nx_apu.c).
 * Streams 48 kHz 16-bit stereo PCM through a looping IDirectSoundBuffer8
 * ring buffer backed by the real MCPX APU (works on both retail Xbox and xemu).
 */
#include <xboxkrnl/xboxkrnl.h>
#include <dsound.h>

#include <stdio.h>
#include <string.h>

#include "nx.h"

extern "C" {

enum {
    RX_AUDIO_SAMPLE_RATE = 48000,
    RX_AUDIO_CHANNELS    = 2,
    RX_AUDIO_BYTES_FRAME = RX_AUDIO_CHANNELS * 2,
    RX_AUDIO_CHUNK_FRAME = 1024,
    RX_AUDIO_CHUNK_BYTES = RX_AUDIO_CHUNK_FRAME * RX_AUDIO_BYTES_FRAME,
};

static LPDIRECTSOUND8 g_dsound = NULL;
static LPDIRECTSOUNDBUFFER g_buffer = NULL;
static HANDLE g_thread = NULL;
static void (*g_fill)(short *samples, unsigned long frames) = NULL;
static unsigned long g_ring_bytes = 0;
static unsigned long g_write_offset = 0;
static unsigned long g_last_play = 0;
static volatile unsigned long g_consumed = 0;
static volatile unsigned long g_underruns = 0;
static volatile unsigned long long g_mix_cycles = 0;
static volatile LONG g_running = 0;

static unsigned long long read_tsc(void)
{
    unsigned long lo, hi;
    __asm__ __volatile__("rdtsc" : "=a"(lo), "=d"(hi));
    return ((unsigned long long)hi << 32) | lo;
}

static DWORD WINAPI audio_thread(LPVOID param)
{
    (void)param;
    short scratch[RX_AUDIO_CHUNK_FRAME * RX_AUDIO_CHANNELS];

    while (g_running)
    {
        DWORD play_pos = 0, write_pos = 0;
        if (SUCCEEDED(g_buffer->GetCurrentPosition(&play_pos, &write_pos)))
        {
            unsigned long played = (play_pos >= g_last_play)
                ? (play_pos - g_last_play)
                : (g_ring_bytes - g_last_play + play_pos);
            g_last_play = play_pos;
            g_consumed += played / RX_AUDIO_BYTES_FRAME;

            unsigned long queued = (g_write_offset >= play_pos)
                ? (g_write_offset - play_pos)
                : (g_ring_bytes - play_pos + g_write_offset);

            if (queued == 0)
                g_underruns++;

            while (g_ring_bytes - queued > RX_AUDIO_CHUNK_BYTES)
            {
                unsigned long long t0 = read_tsc();
                g_fill(scratch, RX_AUDIO_CHUNK_FRAME);
                g_mix_cycles += read_tsc() - t0;

                LPVOID ptr1 = NULL, ptr2 = NULL;
                DWORD len1 = 0, len2 = 0;
                if (SUCCEEDED(g_buffer->Lock(g_write_offset, RX_AUDIO_CHUNK_BYTES,
                        &ptr1, &len1, &ptr2, &len2, 0)))
                {
                    if (ptr1 && len1)
                        memcpy(ptr1, scratch, len1);
                    if (ptr2 && len2)
                        memcpy(ptr2, ((const unsigned char *)scratch) + len1, len2);
                    g_buffer->Unlock(ptr1, len1, ptr2, len2);
                }
                g_write_offset = (g_write_offset + RX_AUDIO_CHUNK_BYTES) % g_ring_bytes;
                queued += RX_AUDIO_CHUNK_BYTES;
            }
        }
        DirectSoundDoWork();
        Sleep(8);
    }
    return 0;
}

int nx_audio_start(void (*fill)(short *samples, unsigned long frames), const char *path, int small)
{
    (void)path;
    if (g_buffer)
        return 1;
    if (!fill)
        return 0;

    HRESULT hr = DirectSoundCreate(NULL, &g_dsound, NULL);
    if (FAILED(hr) || !g_dsound)
    {
        char line[128];
        snprintf(line, sizeof(line), "halo3-xbox: rxdk audio DirectSoundCreate failed (%08lx)\n", (unsigned long)hr);
        nx_print(line);
        return 0;
    }

    WAVEFORMATEX wfx;
    memset(&wfx, 0, sizeof(wfx));
    wfx.wFormatTag = WAVE_FORMAT_PCM;
    wfx.nChannels = RX_AUDIO_CHANNELS;
    wfx.nSamplesPerSec = RX_AUDIO_SAMPLE_RATE;
    wfx.wBitsPerSample = 16;
    wfx.nBlockAlign = RX_AUDIO_BYTES_FRAME;
    wfx.nAvgBytesPerSec = RX_AUDIO_SAMPLE_RATE * RX_AUDIO_BYTES_FRAME;

    g_ring_bytes = (small ? 4UL : 8UL) * RX_AUDIO_CHUNK_BYTES;

    DSBUFFERDESC desc;
    memset(&desc, 0, sizeof(desc));
    desc.dwSize = sizeof(desc);
    desc.dwFlags = DSBCAPS_CTRLVOLUME;
    desc.dwBufferBytes = g_ring_bytes;
    desc.lpwfxFormat = &wfx;

    hr = g_dsound->CreateSoundBuffer(&desc, &g_buffer, NULL);
    if (FAILED(hr) || !g_buffer)
    {
        char line[128];
        snprintf(line, sizeof(line), "halo3-xbox: rxdk audio CreateSoundBuffer failed (%08lx)\n", (unsigned long)hr);
        nx_print(line);
        g_dsound->Release();
        g_dsound = NULL;
        return 0;
    }

    /* Pre-fill with silence before starting playback. */
    LPVOID ptr1 = NULL, ptr2 = NULL;
    DWORD len1 = 0, len2 = 0;
    if (SUCCEEDED(g_buffer->Lock(0, g_ring_bytes, &ptr1, &len1, &ptr2, &len2, 0)))
    {
        if (ptr1 && len1)
            memset(ptr1, 0, len1);
        if (ptr2 && len2)
            memset(ptr2, 0, len2);
        g_buffer->Unlock(ptr1, len1, ptr2, len2);
    }

    g_fill = fill;
    g_write_offset = 0;
    g_last_play = 0;
    g_running = 1;
    g_buffer->Play(0, 0, DSBPLAY_LOOPING);

    g_thread = CreateThread(NULL, 65536, audio_thread, NULL, 0, NULL);
    if (g_thread)
        SetThreadPriority(g_thread, THREAD_PRIORITY_HIGHEST);

    nx_print("halo3-xbox: rxdk audio started (DirectSound 48kHz stereo)\n");
    return 1;
}

void nx_audio_statistics(unsigned long *consumed_count, unsigned long *underrun_count,
    unsigned long long *cycles, unsigned long *bytes)
{
    if (consumed_count) *consumed_count = g_consumed;
    if (underrun_count) *underrun_count = g_underruns;
    if (cycles)         *cycles = g_mix_cycles;
    if (bytes)          *bytes = g_ring_bytes;
}

int nx_apu_start(void (*fill)(short *samples, unsigned long frames), int small)
{
    return nx_audio_start(fill, "dsound", small);
}

void nx_apu_statistics(unsigned long *consumed_count, unsigned long *underrun_count,
    unsigned long long *cycles, unsigned long *bytes)
{
    nx_audio_statistics(consumed_count, underrun_count, cycles, bytes);
}

} /* extern "C" */
