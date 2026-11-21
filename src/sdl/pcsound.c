//
// Copyright(C) 2001-2005 Simon Howard
//
// You can redistribute and/or modify this program under the terms of the
// GNU General Public License version 2 as published by the Free Software
// Foundation, or any later version. This program is distributed WITHOUT
// ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
// FITNESS FOR A PARTICULAR PURPOSE.
//
//
// SDL PC speaker code. This emulates a PC speaker using SDL's audio API
//

#include <SDL.h>
#include <math.h>
#include <string.h>
#include <assert.h>
#include <inttypes.h>

#include "sw.h"
#include "swsound.h"
#include "psp_stats.h"

#ifdef SOPWITH_PSP
#include <pspkernel.h>
#include <pspaudio.h>
#define AUDIO_RATE 44100  /* native PSP channel rate (no SRC channel needed) */
#else
#define AUDIO_RATE 48000
#endif

#define VOLUME 9000 /* out of 1 << 15; was 4000 (too quiet) then 20000 (too loud) */
#define FILTER_KERNEL_LEN 51
#define OVERSAMPLE_FACTOR 4  /* was 25: the callback ate ~88% of the PSP CPU */

// The following values give the cutoff range for our band-pass
// filter. These frequencies come from a frequency analysis of
// the LGR video "Playing Silpheed on an IBM 5150 PC".
#define FILTER_LOW_CUTOFF_FREQ  1500 /* hz */
#define FILTER_HI_CUTOFF_FREQ   6000 /* hz */

#define TIMER_FREQ 1193280

struct filter {
	float *kernel;
	size_t kernel_len;
	// Circular buffer of recent samples:
	float *samples;
	int samples_next;
};

// The band-pass "tinny" PC-speaker filter removes everything below 1.5 kHz
// (engine and low tones almost disappear) and costs a 51-tap FIR per sample,
// so it is off by default on the PSP (snd_tinnyfilter in the config re-enables it).
#ifdef SOPWITH_PSP
bool snd_tinnyfilter = 0;
#else
bool snd_tinnyfilter = 1;
#endif
static bool sound_initted = false;
static bool speaker_on = false;
static SDL_AudioDeviceID audio_dev;
static int output_freq;
static struct filter tinny_filter;
static float current_freq = 0xff;
static volatile unsigned int cb_count;   // callbacks run, for the watchdog
// times the tone went from sounding to 0 (explosion-tune rest); only the audio
// thread writes it, Speaker_Watchdog() reports it
static volatile unsigned int rest_guard;
// where the audio thread is: 0 idle, 1 swsndupdate, 2 phase fix-up/synth/filter,
// 3 callback done, 4 inside sceAudioOutputBlocking (for the stall report)
static volatile int audio_stage;

// The history buffer holds every sample twice (at p and p + kernel_len), so
// the kernel_len most recent samples are always contiguous, oldest first,
// starting at samples_next: no modulo needed in the inner loop.
static float FilterNext(struct filter *f, float sample)
{
	const float *k = f->kernel;
	const float *s;
	float accum = 0.0f;
	int i, n = (int) f->kernel_len;

	f->samples[f->samples_next] = sample;
	f->samples[f->samples_next + n] = sample;
	if (++f->samples_next == n) {
		f->samples_next = 0;
	}

	s = f->samples + f->samples_next;
	for (i = 0; i < n; ++i) {
		accum += k[i] * s[i];
	}

	return accum;
}

static float SincFunction(int idx, int kernel_len, float freq)
{
	// Relative to center of filter kernel.
	idx -= (kernel_len - 1) / 2;
	if (idx == 0) {
		return 1 / M_PI;
	}
	return sin(2 * M_PI * freq * idx) / (idx * M_PI);
}

// https://en.wikipedia.org/wiki/Window_function#Blackman_window
static float BlackmanFunction(int idx, int kernel_len)
{
	return 0.42
	     - 0.5 * cos(2 * M_PI * idx / (kernel_len - 1))
	     + 0.08 * cos(4 * M_PI * idx / (kernel_len - 1));
}

// Initialize f as a lowpass filter.
static void MakeLowPassFilter(struct filter *f, float sample_rate,
                              float cutoff)
{
	int i;

	// Kernel length must be an odd number.
	assert((f->kernel_len % 2) == 1);

	f->kernel = calloc(f->kernel_len, sizeof(float));
	assert(f->kernel != NULL);
	f->samples = calloc(2 * f->kernel_len, sizeof(float));
	assert(f->samples != NULL);
	f->samples_next = 0;

	// For a good intro to how this works, read "The Scientist
	// and Engineer's Guide to Digital Signal Processing" chapter 16.
	for (i = 0; i < f->kernel_len; ++i) {
		// The sinc() function gives the inverse fourier
		// transform of an ideal lowpass filter that rejects
		// everything below the cutoff frequency. Frequency
		// is expressed as a ratio of the sample rate, so will
		// always be in the range 0.0-0.5.
		f->kernel[i] = SincFunction(i, f->kernel_len,
		                            cutoff / sample_rate);
		// It is impossible to realise an ideal lowpass filter
		// in practice, and trying to do so produces a
		// frequency response with ringing around the cutoff
		// frequency. To mitigate this we use a windowing
		// function to smooth the frequency response.
		f->kernel[i] *= BlackmanFunction(i, f->kernel_len);
	}
}

// Spectrally invert given filter.
static void InvertFilter(struct filter *f)
{
	float sum;
	int i;

	sum = 0;
	for (i = 0; i < f->kernel_len; ++i) {
		sum += f->kernel[i];
	}
	for (i = 0; i < f->kernel_len; ++i) {
		f->kernel[i] /= sum;
	}

	// From "The Scientist and Engineer's Guide to Digital Signal
	// Processing", chapter 14:
	// > Example of spectral inversion. [...] A high-pass filter kernel is
	// > formed by changing the sign of each sample in (a), and adding one
	// > to the sample at the center of symmetry. This action in the time
	// > domain inverts frequency spectrum (ie. flips it top-for-bottom)
	for (i = 0; i < f->kernel_len; ++i) {
		f->kernel[i] = -f->kernel[i];
	}
	f->kernel[(f->kernel_len - 1) / 2] += 1.0;
}

// Initialize f as a highpass filter.
static void MakeHighPassFilter(struct filter *f, float sample_rate,
                               float cutoff)
{
	MakeLowPassFilter(f, sample_rate, cutoff);

	// See comment in InvertFilter() above.
	// Or in other words: lowpass(f) + highpass(f) = 1.0, so
	// highpass(f) = 1.0 - lowpass(f)
	InvertFilter(f);
}

static void FreeFilter(struct filter *f)
{
	free(f->kernel);
	free(f->samples);
}

static void AddFilters(struct filter *f1, struct filter *f2)
{
	int i;

	assert(f1->kernel_len == f2->kernel_len);
	for (i = 0; i < f1->kernel_len; ++i) {
		f1->kernel[i] += f2->kernel[i];
	}
}

static inline float SquareWave(float time)
{
	int l = (int) time;
	return time - l < 0.5f ? -0.5f : 0.5f;
}

// In generating samples, we oversample the square wave output; this helps
// to avoid aliasing artifacts.
// t0 is the phase (in cycles) of output sample i; step is the phase advance
// of one oversample. Everything is single precision: the PSP FPU has no
// double support, so a stray double constant means slow software emulation.
static float OversampledSquareWave(float t0, float step)
{
	float presample = 0.0f;
	int j;

	for (j = 0; j < OVERSAMPLE_FACTOR; j++) {
		presample += SquareWave(t0 + (float) j * step);
	}
	return presample * (1.0f / (float) OVERSAMPLE_FACTOR);
}

// SDL callback function to generate sound output
#define SYNTH_CHUNK 512
static void SoundCallback(void *userdata, Uint8 *stream8, int len)
{
	static int lasttime;
	static float lastfreq;
	static float synth[SYNTH_CHUNK];
	static int silent_run;  // consecutive zero input samples fed to the filter
	int16_t *stream = (int16_t *) stream8;
	float cur_freq;
	int i, base;
	unsigned int ph = PspStats_CurPhase();
	unsigned int t0 = PspStats_Now(), t1, t_synth = 0, t_filter = 0;

	len /= 2;  // 2 bytes per sample

	audio_stage = 1;
	swsndupdate();
	t1 = PspStats_Now();

	// From here on the stall report says "synth" (2), so a fault in the
	// fix-up below is no longer mistaken for a stall inside swsndupdate.
	audio_stage = 2;

	// current_freq is written by the game thread (Speaker_Output) at any
	// moment, so read it once and use that copy for the whole callback.
	cur_freq = current_freq;

	// lasttime stores the time offset from the last call.
	// We save the time so that the multiple time slices all fit together
	// smoothly. If we have changed frequency since last time, we need to
	// adjust lasttime to the new frequency.
	// Speaker_Output(0) -- a rest in the explosion tune, which keeps playing
	// while explosions overlap -- sets current_freq to 0, and the original
	// `lasttime *= lastfreq / current_freq` then divided by zero. The PSP FPU
	// can raise an exception for that (see PspAudioDisableFpuTraps() below),
	// which parks the audio thread for good. With no tone there is no phase
	// to keep, so just restart it.
	if (cur_freq > 0.0f && lastfreq > 0.0f) {
		lasttime = (int) ((float) lasttime * (lastfreq / cur_freq));
	} else {
		if (cur_freq <= 0.0f && lastfreq > 0.0f) {
			rest_guard++;  // reported by Speaker_Watchdog()
		}
		lasttime = 0;
	}

	// Synthesis and filtering are done in separate passes (the filter state
	// is independent of the synthesis) so each can be timed.
	{
		// phase advance per output sample / per oversample
		float k = cur_freq / (float) output_freq;
		float step = k / (float) OVERSAMPLE_FACTOR;

		for (base = 0; base < len; base += SYNTH_CHUNK) {
			int n = len - base < SYNTH_CHUNK ? len - base : SYNTH_CHUNK;
			unsigned int a = PspStats_Now(), b, c;

			// Speaker off and the filter history already all zero:
			// the output is exactly zero, skip all the work.
			if (!speaker_on && silent_run >= (int) tinny_filter.kernel_len) {
				memset(stream + base, 0, n * sizeof(int16_t));
				c = PspStats_Now();
				t_synth += c - a;
				continue;
			}

			for (i = 0; i < n; ++i) {
				synth[i] = speaker_on
				    ? OversampledSquareWave((float) (base + i + lasttime) * k,
				                            step)
				    : 0.0f;
			}
			silent_run = speaker_on ? 0 : silent_run + n;
			b = PspStats_Now();
			for (i = 0; i < n; ++i) {
				float sample = FilterNext(&tinny_filter, synth[i]);

				{
				int v = (int) (sample * VOLUME);

				stream[base + i] = v > 32767 ? 32767 : v < -32768 ? -32768 : v;
			}
			}
			c = PspStats_Now();
			t_synth += b - a;
			t_filter += c - b;
		}
	}

	lasttime += len;
	if (cur_freq > 0.1f) {
		lasttime = lasttime % (int) (1000 * output_freq / cur_freq);
	} else {
		lasttime = 0;  // silent: nothing to keep in phase, and no unbounded growth
	}
	lastfreq = cur_freq;

	audio_stage = 3;
	cb_count++;
	PspStats_AudioAdd(ph, t1 - t0, t_synth, t_filter, PspStats_Now() - t0);
}

void Speaker_Output(unsigned short count)
{
	if (!count) {
		current_freq = 0;
		speaker_on = false;
		return;
	}
	speaker_on = true;
	current_freq = TIMER_FREQ / (float) count;
}

void Speaker_Off(void)
{
	speaker_on = false;
}

#ifdef SOPWITH_PSP
static void PspAudioStop(void);
#endif

void Speaker_Shutdown(void)
{
	if (!sound_initted) {
		return;
	}

#ifdef SOPWITH_PSP
	PspAudioStop();
#else
	SDL_QuitSubSystem(SDL_INIT_AUDIO);
#endif

	sound_initted = false;
}

static void InitializeTinnyFilter(unsigned int sample_rate)
{
	struct filter hp_filter;

	// We use a band-pass filter as a model for the PC speaker. Rationale
	// is as follows: the PC speaker is a small, low-quality speaker with
	// no good low-end response; the speaker is usually inside a metal PC
	// case that muffles any high-end response.

	// To get a band-pass filter, we initialize a band-stop filter for
	// our desired frequency range, then spectrally invert it.
	tinny_filter.kernel_len = FILTER_KERNEL_LEN;
	MakeLowPassFilter(&tinny_filter, (float) sample_rate,
	                  FILTER_LOW_CUTOFF_FREQ);

	hp_filter.kernel_len = FILTER_KERNEL_LEN;
	MakeHighPassFilter(&hp_filter, (float) sample_rate,
	                   FILTER_HI_CUTOFF_FREQ);

	AddFilters(&tinny_filter, &hp_filter);
	InvertFilter(&tinny_filter);

	FreeFilter(&hp_filter);
}

static void InitializeNullFilter(void)
{
	static float null_kernel, one_sample[2];
	tinny_filter.kernel_len = 1;
	tinny_filter.kernel = &null_kernel;
	tinny_filter.samples = one_sample;
	tinny_filter.samples_next = 0;

	// We want relatively similar volume whether the filter is on or not.
	// The filter makes things quite a bit quieter.
	null_kernel = 1.0f;
	one_sample[0] = one_sample[1] = 0.0f;
}

#ifdef SOPWITH_PSP
/*
 * Native PSP audio output instead of SDL's audio thread.
 *
 * Measured on hardware: after 30-40 s SDL's audio thread ("SDLAudioP2") ended
 * up WAITING forever (status=4, waitType=1) inside the audio driver, the
 * callback was never called again, and SDL could not open a new device. Here
 * we own the thread and the hardware channel, so a stalled output can be
 * torn down (terminate thread, release channel) and started again.
 */
#define PSP_AUDIO_SAMPLES 1024  /* must be a multiple of 64 */

static int16_t psp_buf[2][PSP_AUDIO_SAMPLES] __attribute__((aligned(64)));

// ---- recursive lock between the audio thread and the game thread ----
static SceUID snd_sema = -1;
static volatile SceUID snd_owner;   // thread id holding the lock, 0 if none
static int snd_depth;               // only touched by the owner

static void SoundLockReset(void)
{
	if (snd_sema >= 0) {
		sceKernelDeleteSema(snd_sema);
	}
	snd_owner = 0;
	snd_depth = 0;
	snd_sema = sceKernelCreateSema("sopwith_snd", 0, 1, 1, NULL);
}

void Speaker_Lock(void)
{
	SceUID me;
	SceUInt timeout = 250000;  // us; never hang the game on a dead owner

	if (snd_sema < 0) {
		return;
	}
	me = sceKernelGetThreadId();
	if (snd_owner == me) {
		snd_depth++;
		return;
	}
	if (sceKernelWaitSema(snd_sema, 1, &timeout) < 0) {
		return;  // timed out / lock reset: carry on unlocked
	}
	snd_owner = me;
	snd_depth = 1;
}

void Speaker_Unlock(void)
{
	SceUID me;

	if (snd_sema < 0) {
		return;
	}
	me = sceKernelGetThreadId();
	if (snd_owner != me) {
		return;  // we never got the lock (timeout)
	}
	if (--snd_depth == 0) {
		snd_owner = 0;
		sceKernelSignalSema(snd_sema, 1);
	}
}
static int psp_channel = -1;
static SceUID psp_thread = -1;
static volatile int psp_run;

// FCR31, the FPU control/status register, is part of each thread's context. Its
// Enable bits (7..11, PSP_FPU_ENABLE_MASK in pspfpu.h) turn an invalid
// operation, division by zero, overflow... into a CPU exception instead of an
// inf/NaN result, and its Cause bits (12..17) record the fault. The libfpu
// reference (sceFpuSetFCR31) and the BSOD overview list "FPU exception" among
// the exceptions that stop a program, and the SDK ships
// pspSdkDisableFPUExceptions() (pspsdk.h, sdk/fpu.S; used by the spharm
// sample) for code like this. The audio thread starts with its own context, so
// it clears the bits itself. Same cfc1/ctc1 sequence as pspFpuGetFCR31() /
// pspFpuSetFCR31() in fpu/pspfpu.c, but inline because this project links only
// pspaudio and psppower, and it leaves rounding mode and flush-to-zero alone.
static void PspAudioDisableFpuTraps(void)
{
	unsigned int fcr;

	__asm__ volatile ("cfc1 %0, $31" : "=r" (fcr));
	fcr &= ~((0x1FU << 7) | (0x3FU << 12));
	__asm__ volatile ("ctc1 %0, $31" : : "r" (fcr));
}

static int PspAudioThread(SceSize args, void *argp)
{
	int cur = 0;

	(void) args;
	(void) argp;
	PspAudioDisableFpuTraps();
	while (psp_run) {
		SoundCallback(NULL, (Uint8 *) psp_buf[cur],
		              PSP_AUDIO_SAMPLES * (int) sizeof(int16_t));
		audio_stage = 4;
		if (sceAudioOutputBlocking(psp_channel, PSP_AUDIO_VOLUME_MAX,
		                           psp_buf[cur]) < 0) {
			sceKernelDelayThread(10000);
		}
		audio_stage = 0;
		cur ^= 1;
	}
	return 0;
}

static void PspAudioStop(void)
{
	psp_run = 0;
	if (psp_thread >= 0) {
		sceKernelTerminateDeleteThread(psp_thread);
		psp_thread = -1;
	}
	if (psp_channel >= 0) {
		sceAudioChRelease(psp_channel);
		psp_channel = -1;
	}
}

static bool OpenAudioDevice(void)
{
	char msg[96];

	psp_channel = sceAudioChReserve(PSP_AUDIO_NEXT_CHANNEL,
	                                PSP_AUDIO_SAMPLES, PSP_AUDIO_FORMAT_MONO);
	if (psp_channel < 0) {
		snprintf(msg, sizeof(msg), "sceAudioChReserve failed: 0x%08x",
		         (unsigned int) psp_channel);
		PspStats_Message(msg);
		psp_channel = -1;
		return false;
	}

	output_freq = AUDIO_RATE;
	memset(psp_buf, 0, sizeof(psp_buf));
	SoundLockReset();
	psp_run = 1;
	psp_thread = sceKernelCreateThread("sopwith_audio", PspAudioThread,
	                                   0x12, 0x10000, PSP_THREAD_ATTR_USER,
	                                   NULL);
	if (psp_thread < 0 || sceKernelStartThread(psp_thread, 0, NULL) < 0) {
		snprintf(msg, sizeof(msg), "audio thread start failed: 0x%08x",
		         (unsigned int) psp_thread);
		PspStats_Message(msg);
		PspAudioStop();
		return false;
	}
	return true;
}
#else
void Speaker_Lock(void) { }
void Speaker_Unlock(void) { }

static SDL_AudioSpec audiospec, audiospec_actual;

static bool OpenAudioDevice(void)
{
	audiospec.samples = 1024;
	audiospec.freq = AUDIO_RATE;
	audiospec.format = AUDIO_S16SYS;
	audiospec.channels = 1;
	audiospec.callback = &SoundCallback;

	audio_dev = SDL_OpenAudioDevice(NULL, 0, &audiospec, &audiospec_actual,
	                                SDL_AUDIO_ALLOW_FREQUENCY_CHANGE);
	if (audio_dev == 0) {
		fprintf(stderr, "Failed to initialize sound: %s\n",
			SDL_GetError());
		return false;
	}

	output_freq = audiospec_actual.freq;
	SDL_PauseAudioDevice(audio_dev, 0);
	return true;
}
#endif

// initialize sound
void Speaker_Init(void)
{
	if (sound_initted) {
		return;
	}

#ifndef SOPWITH_PSP
	SDL_Init(SDL_INIT_AUDIO);
#endif

	// The filter must exist before the audio thread starts calling us.
	if (snd_tinnyfilter) {
		InitializeTinnyFilter(AUDIO_RATE);
	} else {
		InitializeNullFilter();
	}

	if (!OpenAudioDevice()) {
		return;
	}

	atexit(Speaker_Shutdown);
	sound_initted = true;
}

// If the audio thread stops calling us (the game would stay silent for good),
// restart audio output.
void Speaker_Watchdog(void)
{
	static Uint32 last_check;
	static unsigned int last_count;
	static int stalled;
	Uint32 now;

	if (!sound_initted) {
		return;
	}

	now = SDL_GetTicks();
	if (now - last_check < 500) {
		return;
	}
	last_check = now;

#ifdef SOPWITH_PSP
	{
		// Each of these used to be a division by zero in the callback (see
		// SoundCallback). Reported at most every 5 s.
		static unsigned int last_rests;
		static Uint32 last_rest_log;
		unsigned int r = rest_guard;

		if (r != last_rests && now - last_rest_log >= 5000) {
			char msg[96];

			snprintf(msg, sizeof(msg),
			         "audio: %u tone->0 transitions handled so far", r);
			PspStats_Message(msg);
			last_rests = r;
			last_rest_log = now;
		}
	}
#endif

	if (cb_count != last_count) {
		last_count = cb_count;
		stalled = 0;
		return;
	}
	if (++stalled < 4) {  // 2 seconds without a callback
		return;
	}
	stalled = 0;

#ifdef SOPWITH_PSP
	{
		SceKernelThreadInfo ti;
		char msg[200];

		memset(&ti, 0, sizeof(ti));
		ti.size = sizeof(ti);
		if (psp_thread >= 0 && sceKernelReferThreadStatus(psp_thread, &ti) == 0) {
			snprintf(msg, sizeof(msg),
			    "audio stalled 2s: stage=%d (1=swsndupdate 2=synth 4=AudioOutput) "
			    "thread status=%d waitType=%d waitId=0x%08x lock_owner=0x%08x "
			    "cb_count=%u; restarting",
			    audio_stage, ti.status, ti.waitType, (unsigned int) ti.waitId,
			    (unsigned int) snd_owner, cb_count);
		} else {
			snprintf(msg, sizeof(msg),
			    "audio stalled 2s: stage=%d thread gone; restarting",
			    audio_stage);
		}
		PspStats_Message(msg);
	}
	PspAudioStop();
#else
	PspStats_Message("audio callback stalled for 2s: reopening audio output");
#endif
	// (non-PSP: the stuck SDL device is not closed, closing would wait on it)
	PspStats_Message(OpenAudioDevice() ? "audio output restarted"
	                                   : "audio output restart FAILED");
}
