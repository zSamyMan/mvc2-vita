/*
 * mvc2_bgm: a song for a stage added to the PS Vita port (ux0:data/mvc_2/mods/stages/<folder>/bgm.adx), on a computer.
 * A WAV, MP3, FLAC or OGG (and M4A/AAC and others through Windows' own decoders, or ffmpeg elsewhere) made the ADX the
 * port plays: 4-bit, version 3 header, looping, under 8 MB, at the level of the disc's stage songs.
 *
 *   mvc2_bgm [options] SONG...
 *
 * The loop is found by itself (the part of the song that repeats: the longest one that joins cleanly, before the
 * fade-out), or given with --start/--end. The seam gets a 46 ms crossfade, so a rip that does not repeat sample for
 * sample still joins without a click. Each song is written beside it as SONG.adx (or where --output says).
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <sys/stat.h>

#ifdef _WIN32
#define COBJMACROS
#include <windows.h>
#include <shellapi.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#endif

#define DR_MP3_IMPLEMENTATION
#define DR_MP3_NO_STDIO
#include "dr_mp3.h"
#define DR_WAV_IMPLEMENTATION
#define DR_WAV_NO_STDIO
#include "dr_wav.h"
#define DR_FLAC_IMPLEMENTATION
#define DR_FLAC_NO_STDIO
#include "dr_libs/dr_flac.h"
#include <vorbis/vorbisfile.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#ifndef M_SQRT2
#define M_SQRT2 1.41421356237309504880
#endif

#define MAX_FILE 8000000u       /* the port reads a song ahead whole only under 8 MB (dc_adx.c's PRE_ROOM) */
#define HEADER 0x800
#define CUTOFF 500              /* the predictor's cutoff, as the disc's songs and ffmpeg's encoder */
#define TARGET_DB (-17.0)       /* the disc's stage songs' mean level */
#define XFADE 0.046             /* seconds of crossfade into the loop's start, baked in before its end */

typedef struct {
    float* x;                   /* interleaved */
    size_t n;                   /* frames */
    int ch, rate;
} PCM;

static struct {
    double start, end, gain;
    int have_loop, whole, have_gain, rate, preview;
    const char* output;
} opt;

/* ---- files, with UTF-8 names on Windows too ---- */

static FILE* u8open(const char* name, const char* mode) {
#ifdef _WIN32
    wchar_t w[4096], m[8];
    if (!MultiByteToWideChar(CP_UTF8, 0, name, -1, w, 4096) || !MultiByteToWideChar(CP_UTF8, 0, mode, -1, m, 8)) {
        return NULL;
    }
    return _wfopen(w, m);
#else
    return fopen(name, mode);
#endif
}

static int is_dir(const char* p) {
#ifdef _WIN32
    wchar_t w[4096];
    DWORD a;
    if (!MultiByteToWideChar(CP_UTF8, 0, p, -1, w, 4096)) {
        return 0;
    }
    a = GetFileAttributesW(w);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
#else
    struct stat st;
    return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
#endif
}

static uint8_t* read_all(const char* name, size_t* size) {
    FILE* f = u8open(name, "rb");
    uint8_t* d = NULL;
    size_t cap = 0, n = 0;
    if (f == NULL) {
        return NULL;
    }
    for (;;) {
        size_t r;
        if (n == cap) {
            uint8_t* t;
            cap = cap ? cap * 2 : 1 << 20;
            t = realloc(d, cap);
            if (t == NULL) {
                free(d);
                fclose(f);
                return NULL;
            }
            d = t;
        }
        r = fread(d + n, 1, cap - n, f);
        n += r;
        if (r == 0) {
            break;
        }
    }
    fclose(f);
    *size = n;
    return d;
}

static const char* ext_of(const char* name) {
    const char* dot = strrchr(name, '.');
    const char* sl = strrchr(name, '/');
    const char* bs = strrchr(name, '\\');
    if (bs > sl) {
        sl = bs;
    }
    return dot != NULL && (sl == NULL || dot > sl) ? dot + 1 : "";
}

static int ext_is(const char* name, const char* e) {
    const char* x = ext_of(name);
    while (*x && *e && tolower((unsigned char)*x) == *e) {
        x++, e++;
    }
    return *x == 0 && *e == 0;
}

/* ---- decoding ---- */

typedef struct {
    const uint8_t* d;
    size_t n, at;
} MEM;

static size_t mem_read(void* p, size_t s, size_t k, void* src) {
    MEM* m = src;
    size_t want = s * k, left = m->n - m->at;
    if (s == 0) {
        return 0;
    }
    if (want > left) {
        want = left / s * s;
    }
    memcpy(p, m->d + m->at, want);
    m->at += want;
    return want / s;
}

static int mem_seek(void* src, ogg_int64_t off, int whence) {
    MEM* m = src;
    ogg_int64_t to = whence == SEEK_SET ? off : whence == SEEK_CUR ? (ogg_int64_t)m->at + off : (ogg_int64_t)m->n + off;
    if (to < 0 || to > (ogg_int64_t)m->n) {
        return -1;
    }
    m->at = (size_t)to;
    return 0;
}

static long mem_tell(void* src) {
    return (long)((MEM*)src)->at;
}

static int decode_ogg(const uint8_t* d, size_t n, PCM* p) {
    MEM m = { d, n, 0 };
    ov_callbacks cb = { mem_read, mem_seek, NULL, mem_tell };
    OggVorbis_File vf;
    vorbis_info* vi;
    size_t cap = 0;
    int sect;
    if (ov_open_callbacks(&m, &vf, NULL, 0, cb) != 0) {
        return 0;
    }
    vi = ov_info(&vf, -1);
    p->ch = vi->channels;
    p->rate = (int)vi->rate;
    p->n = 0;
    p->x = NULL;
    for (;;) {
        float** pcm;
        long got = ov_read_float(&vf, &pcm, 4096, &sect);
        long i;
        int c;
        if (got == OV_HOLE) {
            continue;
        }
        if (got <= 0) {
            break;
        }
        if (vi->channels != p->ch) {      /* a chained file whose parts differ: only the first part's layout */
            break;
        }
        if (p->n + (size_t)got > cap) {
            float* t;
            cap = (p->n + (size_t)got) * 2;
            t = realloc(p->x, cap * (size_t)p->ch * sizeof(float));
            if (t == NULL) {
                break;
            }
            p->x = t;
        }
        for (i = 0; i < got; i++) {
            for (c = 0; c < p->ch; c++) {
                p->x[(p->n + (size_t)i) * (size_t)p->ch + (size_t)c] = pcm[c][i];
            }
        }
        p->n += (size_t)got;
    }
    ov_clear(&vf);
    return p->n > 0;
}

#ifdef _WIN32
/* M4A, AAC, WMA and whatever else Windows' Media Foundation decodes, as 32-bit float */
static int decode_mf(const char* name, PCM* p) {
    wchar_t w[4096];
    IMFSourceReader* r = NULL;
    IMFMediaType *want = NULL, *got = NULL;
    UINT32 ch = 0, rate = 0, bits = 0;
    HRESULT hr = S_OK;
    size_t cap = 0;
    int ok = 0;
    /* loaded only now: Windows' N editions have no Media Foundation, and the program must still start there */
    HMODULE plat = LoadLibraryW(L"mfplat.dll"), rw = LoadLibraryW(L"mfreadwrite.dll");
    HRESULT(WINAPI * startup)(ULONG, DWORD);
    HRESULT(WINAPI * shutdown)(void);
    HRESULT(WINAPI * create_type)(IMFMediaType**);
    HRESULT(WINAPI * create_reader)(LPCWSTR, IMFAttributes*, IMFSourceReader**);
    if (plat == NULL || rw == NULL) {
        fprintf(stderr, "  this Windows has no Media Foundation (an N edition?): install the Media Feature Pack, or "
                        "give a WAV, MP3, FLAC or OGG\n");
        return 0;
    }
    startup = (void*)GetProcAddress(plat, "MFStartup");
    shutdown = (void*)GetProcAddress(plat, "MFShutdown");
    create_type = (void*)GetProcAddress(plat, "MFCreateMediaType");
    create_reader = (void*)GetProcAddress(rw, "MFCreateSourceReaderFromURL");
    if (!startup || !shutdown || !create_type || !create_reader ||
        !MultiByteToWideChar(CP_UTF8, 0, name, -1, w, 4096)) {
        return 0;
    }
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (FAILED(startup(MF_VERSION, MFSTARTUP_LITE))) {
        return 0;
    }
    if (FAILED(hr = create_reader(w, NULL, &r))) {
        goto done;
    }
    IMFSourceReader_SetStreamSelection(r, (DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE);
    IMFSourceReader_SetStreamSelection(r, (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, TRUE);
    if (FAILED(create_type(&want))) {
        goto done;
    }
    IMFMediaType_SetGUID(want, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio);
    IMFMediaType_SetGUID(want, &MF_MT_SUBTYPE, &MFAudioFormat_Float);
    hr = IMFSourceReader_SetCurrentMediaType(r, (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, NULL, want);
    if (FAILED(hr)) {   /* some decoders give 16-bit PCM only */
        IMFMediaType_SetGUID(want, &MF_MT_SUBTYPE, &MFAudioFormat_PCM);
        IMFMediaType_SetUINT32(want, &MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
        hr = IMFSourceReader_SetCurrentMediaType(r, (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, NULL, want);
    }
    if (FAILED(hr) || FAILED(hr = IMFSourceReader_GetCurrentMediaType(r, (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, &got))) {
        goto done;
    }
    IMFMediaType_GetUINT32(got, &MF_MT_AUDIO_NUM_CHANNELS, &ch);
    IMFMediaType_GetUINT32(got, &MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate);
    IMFMediaType_GetUINT32(got, &MF_MT_AUDIO_BITS_PER_SAMPLE, &bits);
    if (ch < 1 || rate < 8000 || (bits != 32 && bits != 16)) {
        goto done;
    }
    p->ch = (int)ch;
    p->rate = (int)rate;
    p->n = 0;
    p->x = NULL;
    for (;;) {
        DWORD flags = 0;
        IMFSample* s = NULL;
        IMFMediaBuffer* b = NULL;
        BYTE* data;
        DWORD len;
        if (FAILED(IMFSourceReader_ReadSample(r, (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0, NULL, &flags, NULL, &s))) {
            break;
        }
        if (s == NULL) {
            if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
                break;
            }
            continue;
        }
        if (SUCCEEDED(IMFSample_ConvertToContiguousBuffer(s, &b)) && SUCCEEDED(IMFMediaBuffer_Lock(b, &data, NULL, &len))) {
            size_t k = len / (bits / 8 * ch), j;
            if (p->n + k > cap) {
                float* t;
                cap = (p->n + k) * 2;
                t = realloc(p->x, cap * ch * sizeof(float));
                if (t != NULL) {
                    p->x = t;
                } else {
                    k = 0;
                }
            }
            if (bits == 32) {
                memcpy(p->x + p->n * ch, data, k * ch * sizeof(float));
            } else {
                for (j = 0; j < k * ch; j++) {
                    p->x[p->n * ch + j] = ((const int16_t*)data)[j] / 32768.0f;
                }
            }
            p->n += k;
            IMFMediaBuffer_Unlock(b);
        }
        if (b) {
            IMFMediaBuffer_Release(b);
        }
        IMFSample_Release(s);
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
            break;
        }
    }
    ok = p->n > 0;
done:
    if (!ok && getenv("MVC2_BGM_DEBUG") != NULL) {
        fprintf(stderr, "  Media Foundation: 0x%08lx\n", (unsigned long)hr);
    }
    if (got) {
        IMFMediaType_Release(got);
    }
    if (want) {
        IMFMediaType_Release(want);
    }
    if (r) {
        IMFSourceReader_Release(r);
    }
    shutdown();
    return ok;
}
#else
/* the other formats through ffmpeg, if it is installed: stereo float at the song's own rate (asked first) */
static int decode_ffmpeg(const char* name, PCM* p) {
    char cmd[8192], q[4096 * 4 + 3];
    size_t i, k = 0, cap = 0;
    FILE* f;
    int rate = 0;
    q[k++] = '\'';
    for (i = 0; name[i] && k < sizeof q - 6; i++) {    /* the name in single quotes for the shell */
        if (name[i] == '\'') {
            memcpy(q + k, "'\\''", 4);
            k += 4;
        } else {
            q[k++] = name[i];
        }
    }
    q[k++] = '\'';
    q[k] = 0;
    snprintf(cmd, sizeof cmd, "ffprobe -v error -select_streams a:0 -show_entries stream=sample_rate -of csv=p=0 %s", q);
    f = popen(cmd, "r");
    if (f == NULL) {
        return 0;
    }
    if (fscanf(f, "%d", &rate) != 1) {
        rate = 0;
    }
    pclose(f);
    if (rate < 8000 || rate > 192000) {
        return 0;
    }
    snprintf(cmd, sizeof cmd, "ffmpeg -nostdin -v error -i %s -vn -ac 2 -f f32le -", q);
    f = popen(cmd, "r");
    if (f == NULL) {
        return 0;
    }
    p->ch = 2;
    p->rate = rate;
    p->n = 0;
    p->x = NULL;
    for (;;) {
        size_t r;
        if (p->n * 2 + 8192 > cap) {
            float* t;
            cap = (p->n * 2 + 8192) * 2;
            t = realloc(p->x, cap * sizeof(float));
            if (t == NULL) {
                break;
            }
            p->x = t;
        }
        r = fread(p->x + p->n * 2, sizeof(float) * 2, 4096, f);
        if (r == 0) {
            break;
        }
        p->n += r;
    }
    pclose(f);
    return p->n > 0;
}
#endif

static const char* decode(const char* name, PCM* p) {
    size_t size;
    uint8_t* d;
    float* x = NULL;
    unsigned ch = 0, rate = 0;
    uint64_t n = 0;
    memset(p, 0, sizeof *p);
    if (ext_is(name, "wav") || ext_is(name, "mp3") || ext_is(name, "flac") || ext_is(name, "ogg")) {
        d = read_all(name, &size);
        if (d == NULL) {
            return "could not be opened";
        }
        if (ext_is(name, "wav")) {
            drwav_uint64 k;
            x = drwav_open_memory_and_read_pcm_frames_f32(d, size, &ch, &rate, &k, NULL);
            n = k;
        } else if (ext_is(name, "mp3")) {
            drmp3_config c;
            drmp3_uint64 k;
            x = drmp3_open_memory_and_read_pcm_frames_f32(d, size, &c, &k, NULL);
            ch = c.channels;
            rate = c.sampleRate;
            n = k;
        } else if (ext_is(name, "flac")) {
            drflac_uint64 k;
            x = drflac_open_memory_and_read_pcm_frames_f32(d, size, &ch, &rate, &k, NULL);
            n = k;
        } else {
            int ok = decode_ogg(d, size, p);
            free(d);
            return ok ? NULL : "is not an Ogg Vorbis file";
        }
        free(d);
        if (x == NULL || n == 0 || ch < 1) {
            return "could not be decoded";
        }
        /* copied into memory of our own (the dr_libs' allocations are freed by their own calls) */
        p->x = malloc((size_t)n * ch * sizeof(float));
        if (p->x == NULL) {
            return "is too large";
        }
        memcpy(p->x, x, (size_t)n * ch * sizeof(float));
        free(x);    /* dr_libs allocate with malloc by default */
        p->n = (size_t)n;
        p->ch = (int)ch;
        p->rate = (int)rate;
        return NULL;
    }
#ifdef _WIN32
    return decode_mf(name, p) ? NULL : "could not be decoded (Windows has no decoder for it)";
#else
    return decode_ffmpeg(name, p) ? NULL : "could not be decoded: WAV, MP3, FLAC and OGG are read by this tool; for "
                                           "other formats (M4A, AAC, OPUS...) install ffmpeg";
#endif
}

/* stereo at most (the port plays one or two channels); more are folded into two */
static void to_stereo(PCM* p) {
    size_t i;
    if (p->ch <= 2) {
        return;
    }
    for (i = 0; i < p->n; i++) {
        const float* s = p->x + i * (size_t)p->ch;
        float l = s[0], r = s[1];
        int c;
        for (c = 2; c < p->ch; c++) {   /* centre and the rest to both sides, at -3 dB */
            l += s[c] * 0.7071f;
            r += s[c] * 0.7071f;
        }
        p->x[i * 2] = l;
        p->x[i * 2 + 1] = r;
    }
    p->ch = 2;
}

/* ---- resampling: windowed sinc, 64 taps, 512 phases interpolated ---- */

#define RS_H 32
#define RS_PH 512

static float* resample(const float* in, size_t n, int ch, int from, int to, size_t* nout) {
    double fc = to < from ? (double)to / from * 0.97 : 0.97;
    double step = (double)from / to;
    size_t m = (size_t)((double)n * to / from), i;
    float* out;
    float* tab;
    int p, j;
    *nout = m;
    out = malloc((m ? m : 1) * (size_t)ch * sizeof(float));
    if (out == NULL) {
        return NULL;
    }
    if (from == to) {
        memcpy(out, in, n * (size_t)ch * sizeof(float));
        return out;
    }
    tab = malloc((RS_PH + 1) * 2 * RS_H * sizeof(float));
    if (tab == NULL) {
        free(out);
        return NULL;
    }
    for (p = 0; p <= RS_PH; p++) {
        for (j = -RS_H + 1; j <= RS_H; j++) {
            double d = j - (double)p / RS_PH, x = M_PI * fc * d, w;
            double s = d == 0 ? fc : sin(x) / (M_PI * d);
            double u = d / RS_H;    /* Blackman over -1..1 */
            w = fabs(u) >= 1 ? 0 : 0.42 + 0.5 * cos(M_PI * u) + 0.08 * cos(2 * M_PI * u);
            tab[p * 2 * RS_H + j + RS_H - 1] = (float)(s * w);
        }
    }
    for (i = 0; i < m; i++) {
        double t = i * step;
        long base = (long)t;
        double pf = (t - base) * RS_PH;
        int p0 = (int)pf, c;
        float fr = (float)(pf - p0), k[2 * RS_H];
        const float *a = tab + p0 * 2 * RS_H, *b = a + 2 * RS_H;
        for (j = 0; j < 2 * RS_H; j++) {
            k[j] = a[j] + (b[j] - a[j]) * fr;
        }
        for (c = 0; c < ch; c++) {
            float acc = 0;
            for (j = 0; j < 2 * RS_H; j++) {
                long q = base + j - RS_H + 1;
                if (q >= 0 && (size_t)q < n) {
                    acc += k[j] * in[(size_t)q * ch + c];
                }
            }
            out[i * ch + c] = acc;
        }
    }
    free(tab);
    return out;
}

/* ---- an FFT (radix 2, in place) ---- */

static void fft(double* re, double* im, int n, int inverse) {
    int i, j, len;
    for (i = 1, j = 0; i < n; i++) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) {
            j ^= bit;
        }
        j ^= bit;
        if (i < j) {
            double t = re[i];
            re[i] = re[j];
            re[j] = t;
            t = im[i];
            im[i] = im[j];
            im[j] = t;
        }
    }
    for (len = 2; len <= n; len <<= 1) {
        double a = 2 * M_PI / len * (inverse ? 1 : -1);
        double wr = cos(a), wi = sin(a);
        for (i = 0; i < n; i += len) {
            double cr = 1, ci = 0;
            for (j = 0; j < len / 2; j++) {
                double *ur = re + i + j, *ui = im + i + j, *vr = re + i + j + len / 2, *vi = im + i + j + len / 2;
                double tr = *vr * cr - *vi * ci, ti = *vr * ci + *vi * cr, t;
                *vr = *ur - tr;
                *vi = *ui - ti;
                *ur += tr;
                *ui += ti;
                t = cr * wr - ci * wi;
                ci = cr * wi + ci * wr;
                cr = t;
            }
        }
    }
    if (inverse) {
        for (i = 0; i < n; i++) {
            re[i] /= n;
            im[i] /= n;
        }
    }
}

/* ---- the loop: where the song starts repeating itself ---- */

#define AN_RATE 11025
#define AN_HOP 256
#define AN_WIN 1024
#define AN_LO 4
#define AN_BINS 196             /* ~40 Hz to 2 kHz */
#define MAX_CANDS 12

typedef struct {
    double spec, wave, later;
    long a, L;                  /* in analysis frames */
    long s, e;                  /* in samples at the output's rate */
} CAND;

static int cmp_double(const void* a, const void* b) {
    double x = *(const double*)a, y = *(const double*)b;
    return x < y ? -1 : x > y;
}

/* the spectral pass, at 11025 Hz mono: for each loop length (25 s and up), the best match of the song with itself
   that far on, over 6 s, before the fade-out. The local peaks of the score over the lengths are the candidates */
static int spectral(const float* mono, size_t n, double max_end_s, CAND* out, double* fade_s) {
    long nf = n > AN_WIN ? (long)((n - AN_WIN) / AN_HOP) : 0, f, L, W, a0, fade, i, lmin, ncand = 0;
    float* spec;
    double *rms, *loud, *sorted, *sc, ref, top = -2, re[AN_WIN], im[AN_WIN], hann[AN_WIN];
    long* at;
    if (nf < 2000) {    /* under ~46 s: too short to look for a loop of 25 s and more */
        return 0;
    }
    spec = malloc((size_t)nf * AN_BINS * sizeof(float));
    rms = malloc(nf * sizeof(double));
    loud = malloc(nf * sizeof(double));
    sorted = malloc(nf * sizeof(double));
    sc = calloc(nf, sizeof(double));
    at = calloc(nf, sizeof(long));
    if (!spec || !rms || !loud || !sorted || !sc || !at) {
        return 0;
    }
    for (i = 0; i < AN_WIN; i++) {
        hann[i] = 0.5 - 0.5 * cos(2 * M_PI * i / (AN_WIN - 1));
    }
    for (f = 0; f < nf; f++) {
        double e = 0, mean = 0, norm = 0;
        float* s = spec + (size_t)f * AN_BINS;
        for (i = 0; i < AN_WIN; i++) {
            re[i] = mono[f * AN_HOP + i] * hann[i];
            im[i] = 0;
            e += re[i] * re[i];
        }
        rms[f] = sqrt(e / AN_WIN);
        fft(re, im, AN_WIN, 0);
        for (i = 0; i < AN_BINS; i++) {
            double v = log1p(sqrt(re[AN_LO + i] * re[AN_LO + i] + im[AN_LO + i] * im[AN_LO + i]));
            s[i] = (float)v;
            mean += v;
        }
        mean /= AN_BINS;
        for (i = 0; i < AN_BINS; i++) {
            s[i] -= (float)mean;
            norm += (double)s[i] * s[i];
        }
        norm = sqrt(norm) + 1e-9;
        for (i = 0; i < AN_BINS; i++) {
            s[i] = (float)(s[i] / norm);
        }
    }
    /* the fade-out: the last frame still near the song's level (a 1 s mean against the median) */
    for (f = 0; f < nf; f++) {
        double acc = 0;
        for (i = f - 21; i <= f + 21; i++) {
            if (i >= 0 && i < nf) {
                acc += rms[i];
            }
        }
        loud[f] = acc / 43;
        sorted[f] = loud[f];
    }
    qsort(sorted, nf, sizeof(double), cmp_double);
    ref = nf % 2 ? sorted[nf / 2] : (sorted[nf / 2 - 1] + sorted[nf / 2]) / 2;
    for (fade = nf - 1; fade > 0 && loud[fade] <= ref * 0.5; fade--) {
    }
    *fade_s = (double)fade * AN_HOP / AN_RATE;
    W = (long)(6.0 * AN_RATE / AN_HOP);
    a0 = (long)(4.0 * AN_RATE / AN_HOP);
    lmin = (long)(25.0 * AN_RATE / AN_HOP);
    {
        float* sim = malloc((size_t)nf * sizeof(float));
        for (L = lmin; L < fade - W; L++) {
            long a1 = fade - W - L, len, t, cap = (long)(max_end_s * AN_RATE / AN_HOP) - L;
            if (a1 > cap) {     /* the loop's end must fit in the file */
                a1 = cap;
            }
            double c, best = -2;
            long bi = 0;
            if (a1 <= a0) {
                continue;
            }
            len = a1 + W - a0;
            for (t = 0; t < len; t++) {
                const float *p = spec + (size_t)(a0 + t) * AN_BINS, *q = spec + (size_t)(a0 + t + L) * AN_BINS;
                float d = 0;
                int k;
                for (k = 0; k < AN_BINS; k++) {
                    d += p[k] * q[k];
                }
                sim[t] = d;
            }
            c = 0;
            for (t = 0; t < W; t++) {
                c += sim[t];
            }
            for (t = 0;; t++) {     /* the window's mean over each W */
                if (c > best) {
                    best = c;
                    bi = t;
                }
                if (t + W >= len) {
                    break;
                }
                c += sim[t + W] - sim[t];
            }
            sc[L] = best / W;
            at[L] = a0 + bi;
            if (sc[L] > top) {
                top = sc[L];
            }
        }
        free(sim);
    }
    /* the local peaks over the lengths, within 0.08 of the best, the best 12 */
    for (L = lmin + 1; L < fade - W - 1; L++) {
        if (at[L] == 0 || sc[L] < sc[L - 1] || sc[L] < sc[L + 1] || sc[L] <= top - 0.08) {
            continue;
        }
        if (ncand < MAX_CANDS) {
            out[ncand].spec = sc[L];
            out[ncand].a = at[L];
            out[ncand].L = L;
            ncand++;
        } else {
            long w = 0;
            for (i = 1; i < MAX_CANDS; i++) {
                if (out[i].spec < out[w].spec) {
                    w = i;
                }
            }
            if (sc[L] > out[w].spec) {
                out[w].spec = sc[L];
                out[w].a = at[L];
                out[w].L = L;
            }
        }
    }
    free(spec);
    free(rms);
    free(loud);
    free(sorted);
    free(sc);
    free(at);
    return (int)ncand;
}

static double cosine(const float* a, const float* b, long n) {
    double ab = 0, aa = 0, bb = 0;
    long i;
    for (i = 0; i < n; i++) {
        ab += (double)a[i] * b[i];
        aa += (double)a[i] * a[i];
        bb += (double)b[i] * b[i];
    }
    return ab / (sqrt(aa * bb) + 1e-12);
}

/* the waveform pass at the output's rate: the end that lines the audio after it up with the audio after the start,
   searched 68 ms each side of the spectral pass's (FFT correlation of 1 s), then checked 3 and 6 s further on */
static void refine(const float* m, size_t n, int rate, CAND* c) {
    long N = rate, R = (long)(0.068 * rate), M = 2 * R + N, P = 1, k, best = 0, e0;
    double hop = (double)AN_HOP / AN_RATE, *ar, *ai, *br, *bi, *en, bestc = -2, segn = 0;
    int d;
    c->s = (long)(c->a * hop * rate) / 32 * 32;
    e0 = (long)((c->a + c->L) * hop * rate);
    c->wave = c->later = -1;
    if (e0 - R < 0 || (size_t)(e0 + R + N) > n || (size_t)(c->s + N) > n) {
        return;
    }
    while (P < M + N) {
        P <<= 1;
    }
    ar = calloc(P, sizeof(double));
    ai = calloc(P, sizeof(double));
    br = calloc(P, sizeof(double));
    bi = calloc(P, sizeof(double));
    en = malloc((M + 1) * sizeof(double));
    if (!ar || !ai || !br || !bi || !en) {
        return;
    }
    for (k = 0; k < M; k++) {
        ar[k] = m[e0 - R + k];
    }
    for (k = 0; k < N; k++) {
        br[k] = m[c->s + k];
        segn += br[k] * br[k];
    }
    fft(ar, ai, (int)P, 0);
    fft(br, bi, (int)P, 0);
    for (k = 0; k < P; k++) {   /* A * conj(B) */
        double r = ar[k] * br[k] + ai[k] * bi[k], i = ai[k] * br[k] - ar[k] * bi[k];
        ar[k] = r;
        ai[k] = i;
    }
    fft(ar, ai, (int)P, 1);
    en[0] = 0;
    for (k = 0; k < M; k++) {
        en[k + 1] = en[k] + (double)m[e0 - R + k] * m[e0 - R + k];
    }
    for (k = 0; k <= 2 * R; k++) {
        double w = en[k + N] - en[k], cc = ar[k] / (sqrt((w > 0 ? w : 0) * segn) + 1e-12);
        if (cc > bestc) {
            bestc = cc;
            best = k;
        }
    }
    c->e = e0 - R + best;
    c->wave = bestc;
    c->later = 2;
    for (d = 3; d <= 6; d += 3) {
        long o = (long)d * rate;
        if ((size_t)(c->e + o + N) <= n) {
            double v = cosine(m + c->s + o, m + c->e + o, N);
            if (v < c->later) {
                c->later = v;
            }
        }
    }
    if (c->later > 1.5) {
        c->later = 0;
    }
    free(ar);
    free(ai);
    free(br);
    free(bi);
    free(en);
}

/* ---- level ---- */

static double mean_db(const PCM* p) {
    double acc = 0;
    size_t i, k = p->n * (size_t)p->ch;
    for (i = 0; i < k; i++) {
        acc += (double)p->x[i] * p->x[i];
    }
    return 10 * log10(acc / (k ? k : 1) + 1e-20);
}

/* a lookahead limiter at 0.98: the gain each sample needs, its minimum 5 ms ahead, averaged over 5 ms (never above
   what a sample needs), then a 80 ms release */
static void limit(float* x, size_t n, int ch, int rate) {
    long la = rate / 200, i, k;
    float *need = malloc(n * sizeof(float)), *mn = malloc(n * sizeof(float));
    double rel = exp(-1.0 / (0.08 * rate)), g = 1, acc = 0;
    long* dq = malloc(n * sizeof(long));
    long h = 0, t = 0;
    int c, any = 0;
    if (!need || !mn || !dq) {
        return;
    }
    for (i = 0; i < (long)n; i++) {
        float pk = 0;
        for (c = 0; c < ch; c++) {
            float v = fabsf(x[i * ch + c]);
            pk = v > pk ? v : pk;
        }
        need[i] = pk > 0.98f ? 0.98f / pk : 1.0f;
        any |= pk > 0.98f;
    }
    if (!any) {
        free(need);
        free(mn);
        free(dq);
        return;
    }
    /* the minimum over [i, i + la]: a deque, the window moving back from the end */
    for (i = (long)n - 1; i >= 0; i--) {
        while (t > h && need[dq[t - 1]] >= need[i]) {
            t--;
        }
        dq[t++] = i;
        while (dq[h] > i + la) {
            h++;
        }
        mn[i] = need[dq[h]];
    }
    for (i = 0; i < (long)n; i++) {
        double avg;
        acc += mn[i];
        if (i - la - 1 >= 0) {
            acc -= mn[i - la - 1];
        }
        k = i < la ? i + 1 : la + 1;
        avg = acc / k;
        if (avg > need[i]) {
            avg = need[i];
        }
        g = avg < g ? avg : 1 - (1 - g) * rel;
        if (g > avg) {
            g = avg;
        }
        for (c = 0; c < ch; c++) {
            x[i * ch + c] = (float)(x[i * ch + c] * g);
        }
    }
    free(need);
    free(mn);
    free(dq);
}

/* ---- ADX: encoded to decode exactly as the port's dc_adx.c does ---- */

typedef struct {
    int32_t c1, c2;
} COEF;

static COEF coefs(int rate) {
    double z = cos(2.0 * M_PI * CUTOFF / rate), a = M_SQRT2 - z, b = M_SQRT2 - 1.0;
    double c = (a - sqrt((a + b) * (a - b))) / b;
    COEF k = { (int32_t)floor(c * 8192.0), (int32_t)floor(c * c * -4096.0) };
    return k;
}

static int32_t clamp16(int32_t s) {
    return s > 32767 ? 32767 : s < -32768 ? -32768 : s;
}

/* one block of 32 samples of a channel: the scale with the least error, the nibbles chosen against the decoder's
   own history (so the error never builds up) */
static void encode_block(COEF k, const int16_t* x, int stride, int32_t* h1, int32_t* h2, uint8_t* out) {
    int32_t lo = 0, hi = 0, t1 = *h1, t2 = *h2, est, s, best_s = 1;
    double best = 1e300;
    int i;
    for (i = 0; i < 32; i++) {      /* the residual against the input's own history, for the first guess */
        int32_t pr = (k.c1 * t1 >> 12) + (k.c2 * t2 >> 12), d = x[i * stride] - pr;
        lo = d < lo ? d : lo;
        hi = d > hi ? d : hi;
        t2 = t1;
        t1 = x[i * stride];
    }
    est = hi / 7 > -lo / 8 ? hi / 7 : -lo / 8;
    if (est < 1) {
        est = 1;
    }
    for (s = est * 6 / 10; s <= est * 16 / 10 + 1; s += 1 + est / 40) {
        int32_t a1 = *h1, a2 = *h2;
        double err = 0;
        if (s < 1 || s > 8192) {
            continue;
        }
        for (i = 0; i < 32 && err < best; i++) {
            int32_t pr = (k.c1 * a1 >> 12) + (k.c2 * a2 >> 12), d = x[i * stride] - pr, q, y;
            q = (int32_t)lrint((double)d / s);
            q = q > 7 ? 7 : q < -8 ? -8 : q;
            y = clamp16(q * s + pr);
            err += (double)(y - x[i * stride]) * (y - x[i * stride]);
            a2 = a1;
            a1 = y;
        }
        if (err < best) {
            best = err;
            best_s = s;
        }
    }
    s = best_s;
    out[0] = (uint8_t)((s - 1) >> 8);
    out[1] = (uint8_t)(s - 1);
    memset(out + 2, 0, 16);
    for (i = 0; i < 32; i++) {
        int32_t pr = (k.c1 * *h1 >> 12) + (k.c2 * *h2 >> 12), d = x[i * stride] - pr, q, y;
        q = (int32_t)lrint((double)d / s);
        q = q > 7 ? 7 : q < -8 ? -8 : q;
        /* the nibble's neighbour may land closer once clamped: take the better of the two */
        y = clamp16(q * s + pr);
        if (q < 7 && abs(clamp16((q + 1) * s + pr) - x[i * stride]) < abs(y - x[i * stride])) {
            q++;
        } else if (q > -8 && abs(clamp16((q - 1) * s + pr) - x[i * stride]) < abs(y - x[i * stride])) {
            q--;
        }
        y = clamp16(q * s + pr);
        out[2 + i / 2] |= (uint8_t)((q & 15) << (i & 1 ? 0 : 4));
        *h2 = *h1;
        *h1 = y;
    }
}

static void put16(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void put32(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static size_t adx_size(size_t total, int ch) {
    return HEADER + (total + 31) / 32 * 18 * (size_t)ch;
}

/* the whole file: the header as the port reads it (version 3, the loop at 0x18/0x1C/0x24), then the blocks */
static uint8_t* encode(const int16_t* x, size_t total, int ch, int rate, size_t ls, size_t le, size_t* size) {
    size_t blocks = (total + 31) / 32, b;
    uint8_t* d = calloc(1, adx_size(total, ch));
    COEF k = coefs(rate);
    int32_t h[2][2] = { { 0, 0 }, { 0, 0 } };
    int16_t tail[64];
    int c;
    if (d == NULL) {
        return NULL;
    }
    d[0] = 0x80;
    put16(d + 2, HEADER - 4);
    d[4] = 3;
    d[5] = 18;
    d[6] = 4;
    d[7] = (uint8_t)ch;
    put32(d + 8, (uint32_t)rate);
    put32(d + 12, (uint32_t)total);
    put16(d + 16, CUTOFF);
    d[0x12] = 3;
    put16(d + 0x16, 1);
    put32(d + 0x18, 1);
    put32(d + 0x1C, (uint32_t)ls);
    put32(d + 0x20, (uint32_t)(HEADER + ls / 32 * 18 * ch));
    put32(d + 0x24, (uint32_t)le);
    put32(d + 0x28, (uint32_t)adx_size(total, ch));
    memcpy(d + HEADER - 6, "(c)CRI", 6);
    for (b = 0; b < blocks; b++) {
        const int16_t* src = x + b * 32 * ch;
        if ((b + 1) * 32 > total) {     /* the last block: zeros after the end */
            size_t left = total - b * 32;
            memset(tail, 0, sizeof tail);
            memcpy(tail, src, left * ch * sizeof(int16_t));
            src = tail;
        }
        for (c = 0; c < ch; c++) {
            encode_block(k, src + c, ch, &h[c][0], &h[c][1], d + HEADER + (b * ch + c) * 18);
        }
    }
    *size = adx_size(total, ch);
    return d;
}

/* dc_adx.c's decode_block, for the check and the seam's preview: count samples from sample `from`, wrapping at
   the loop as the port does (the history carried over the jump) */
static void adx_decode(const uint8_t* d, int16_t* out, size_t count, size_t from) {
    int ch = d[7];
    uint32_t total = (uint32_t)d[12] << 24 | d[13] << 16 | d[14] << 8 | d[15];
    uint32_t ls = (uint32_t)d[0x1C] << 24 | d[0x1D] << 16 | d[0x1E] << 8 | d[0x1F];
    uint32_t le = (uint32_t)d[0x24] << 24 | d[0x25] << 16 | d[0x26] << 8 | d[0x27];
    uint32_t rate = (uint32_t)d[8] << 24 | d[9] << 16 | d[10] << 8 | d[11];
    COEF k = coefs((int)rate);
    int32_t h[2][2] = { { 0, 0 }, { 0, 0 } }, dec[2][32];
    size_t sample = 0, got = 0;
    int left = 0, c, i;
    (void)total;
    while (got < from + count) {
        if (sample >= le) {
            sample = ls;
            left = 0;
        }
        if (left == 0) {
            const uint8_t* b = d + HEADER + sample / 32 * 18 * ch;
            for (c = 0; c < ch; c++, b += 18) {
                int32_t scale = ((b[0] << 8 | b[1]) & 0x1FFF) + 1, h1 = h[c][0], h2 = h[c][1];
                for (i = 0; i < 32; i++) {
                    int n = b[2 + i / 2] >> (i & 1 ? 0 : 4) & 15;
                    int32_t s = clamp16((n >= 8 ? n - 16 : n) * scale + (k.c1 * h1 >> 12) + (k.c2 * h2 >> 12));
                    dec[c][i] = s;
                    h2 = h1;
                    h1 = s;
                }
                h[c][0] = h1;
                h[c][1] = h2;
            }
            left = 32 - (int)(sample & 31);
        }
        if (got >= from) {
            for (c = 0; c < ch; c++) {
                out[(got - from) * ch + c] = (int16_t)dec[c][sample & 31];
            }
        }
        sample++;
        got++;
        left--;
    }
}

static int write_wav(const char* name, const int16_t* x, size_t n, int ch, int rate) {
    uint8_t h[44];
    FILE* f = u8open(name, "wb");
    uint32_t bytes = (uint32_t)(n * ch * 2);
    if (f == NULL) {
        return 0;
    }
    memcpy(h, "RIFF", 4);
    h[4] = (uint8_t)(bytes + 36), h[5] = (uint8_t)((bytes + 36) >> 8), h[6] = (uint8_t)((bytes + 36) >> 16),
    h[7] = (uint8_t)((bytes + 36) >> 24);
    memcpy(h + 8, "WAVEfmt ", 8);
    h[16] = 16, h[17] = h[18] = h[19] = 0, h[20] = 1, h[21] = 0, h[22] = (uint8_t)ch, h[23] = 0;
    h[24] = (uint8_t)rate, h[25] = (uint8_t)(rate >> 8), h[26] = (uint8_t)(rate >> 16), h[27] = 0;
    {
        uint32_t br = (uint32_t)rate * ch * 2;
        h[28] = (uint8_t)br, h[29] = (uint8_t)(br >> 8), h[30] = (uint8_t)(br >> 16), h[31] = (uint8_t)(br >> 24);
    }
    h[32] = (uint8_t)(ch * 2), h[33] = 0, h[34] = 16, h[35] = 0;
    memcpy(h + 36, "data", 4);
    h[40] = (uint8_t)bytes, h[41] = (uint8_t)(bytes >> 8), h[42] = (uint8_t)(bytes >> 16), h[43] = (uint8_t)(bytes >> 24);
    fwrite(h, 1, 44, f);
    fwrite(x, 2, n * ch, f);   /* little-endian hosts (x86, ARM) */
    return fclose(f) == 0;
}

/* ---- one song ---- */

static void fmt_time(char* b, size_t n, double s) {
    snprintf(b, n, "%d:%06.3f", (int)(s / 60), s - 60 * (int)(s / 60));
}

static void out_name(const char* in, char* out, size_t n, int many) {
    const char* base = in;
    const char *s1 = strrchr(in, '/'), *s2 = strrchr(in, '\\');
    char stem[4096];
    char* dot;
    if (s2 > s1) {
        s1 = s2;
    }
    if (s1) {
        base = s1 + 1;
    }
    if (opt.output != NULL && !many && !is_dir(opt.output)) {
        snprintf(out, n, "%s", opt.output);
        return;
    }
    snprintf(stem, sizeof stem, "%s", opt.output != NULL ? base : in);
    dot = strrchr(stem, '.');
    if (dot != NULL && dot > stem) {
        *dot = 0;
    }
    if (opt.output != NULL) {
        snprintf(out, n, "%s/%s.adx", opt.output, stem);
    } else {
        snprintf(out, n, "%s.adx", stem);
    }
}

static const int RATES[] = { 44100, 40000, 36000, 32000, 30000, 28000, 24000 };

static int convert(const char* in, int many) {
    PCM p;
    const char* err;
    char out[4200], t1[32], t2[32];
    double mean, gain, a_s, b_s, fade_s = 0;
    size_t ls, le, total, i, nm, n11, size;
    float *mono, *m11, *y;
    int rate = 0, ri, ch;
    int16_t* q;
    uint8_t* adx;
    CAND cand[MAX_CANDS];
    int nc = 0, pick = -1;
    printf("%s\n", in);
    fflush(stdout);
    err = decode(in, &p);
    if (err != NULL) {
        fprintf(stderr, "  %s\n", err);
        return 0;
    }
    to_stereo(&p);
    ch = p.ch;
    mean = mean_db(&p);
    gain = opt.have_gain ? opt.gain : TARGET_DB - mean;
    printf("  %d Hz, %s, %s long\n", p.rate, ch == 1 ? "mono" : "stereo",
           (fmt_time(t1, sizeof t1, (double)p.n / p.rate), t1));

    /* the loop, in seconds of the song */
    if (opt.whole) {
        a_s = 0;
        b_s = (double)p.n / p.rate;
    } else if (opt.have_loop) {
        a_s = opt.start;
        b_s = opt.end;
        if (a_s < 0 || b_s <= a_s || b_s > (double)p.n / p.rate + 0.001) {
            fprintf(stderr, "  the loop %.3f s to %.3f s is outside the song (%.3f s)\n", a_s, b_s, (double)p.n / p.rate);
            free(p.x);
            return 0;
        }
    } else {
        mono = malloc(p.n * sizeof(float));
        if (mono == NULL) {
            free(p.x);
            return 0;
        }
        for (i = 0; i < p.n; i++) {
            mono[i] = ch == 1 ? p.x[i] : (p.x[i * 2] + p.x[i * 2 + 1]) * 0.5f;
        }
        printf("  looking for the loop...\n");
        fflush(stdout);
        m11 = resample(mono, p.n, 1, p.rate, AN_RATE, &n11);
        /* the latest end that fits in 8 MB at the lowest rate */
        nc = m11 ? spectral(m11, n11, (double)(MAX_FILE - HEADER) / (18 * ch) * 32 / (p.rate < 24000 ? p.rate : 24000) - 1,
                            cand, &fade_s) : 0;
        free(m11);
        free(mono);
        a_s = 0;
        b_s = (double)p.n / p.rate;
        if (nc > 0) {
            double hop = (double)AN_HOP / AN_RATE, top = 0;
            int j;
            for (j = 0; j < nc; j++) {
                top = cand[j].spec > top ? cand[j].spec : top;
            }
            /* the longest loop that matches about as well as the best (a loop of two passes of a shorter one
               included: the song's own length is kept) */
            for (j = 0; j < nc; j++) {
                if (getenv("MVC2_BGM_DEBUG") != NULL) {
                    printf("    cand %5.1f s at %6.2f: spec %.3f\n", cand[j].L * hop, cand[j].a * hop, cand[j].spec);
                }
                if (cand[j].spec >= top - 0.015 && (pick < 0 || cand[j].L > cand[pick].L)) {
                    pick = j;
                }
            }
            if (top < 0.8) {    /* nothing repeats closely enough */
                pick = -1;
            }
            if (pick >= 0) {
                b_s = (cand[pick].a + cand[pick].L) * hop + 0.1;
            }
        }
    }

    /* the rate: the highest that keeps the file under 8 MB */
    for (ri = 0; ri < (int)(sizeof RATES / sizeof RATES[0]); ri++) {
        int r = opt.rate ? opt.rate : RATES[ri];
        if (r > p.rate && !opt.rate) {      /* never above the song's own rate */
            continue;
        }
        if (adx_size((size_t)(b_s * r) + 1, ch) < MAX_FILE || opt.rate) {
            rate = r;
            break;
        }
    }
    if (rate == 0) {
        rate = p.rate < 24000 ? p.rate : 0;
    }
    if (rate == 0 || adx_size((size_t)(b_s * rate) + 1, ch) >= MAX_FILE) {
        fprintf(stderr, "  the loop is too long for the port's 8 MB (%.0f s; at most about %.0f s in stereo): give a "
                        "shorter one with --start/--end\n", b_s, (MAX_FILE - HEADER) / 36.0 * 32 / 24000);
        free(p.x);
        return 0;
    }

    y = resample(p.x, p.n, ch, p.rate, rate, &nm);
    free(p.x);
    if (y == NULL) {
        fprintf(stderr, "  out of memory\n");
        return 0;
    }

    if (pick >= 0) {    /* the end to the sample, by the waveform */
        float* m = malloc(nm * sizeof(float));
        if (m != NULL) {
            for (i = 0; i < nm; i++) {
                m[i] = ch == 1 ? y[i] : (y[i * 2] + y[i * 2 + 1]) * 0.5f;
            }
            refine(m, nm, rate, &cand[pick]);
            free(m);
        }
        if (cand[pick].wave < 0) {  /* too near the song's end to search: the spectral pass's own */
            double hop = (double)AN_HOP / AN_RATE;
            cand[pick].s = (long)(cand[pick].a * hop * rate) / 32 * 32;
            cand[pick].e = (long)((cand[pick].a + cand[pick].L) * hop * rate);
        }
    }
    if (opt.whole || (!opt.have_loop && pick < 0)) {
        ls = 0;
        le = nm;
        if (!opt.whole) {
            printf("  no part that repeats cleanly was found: the whole song loops (give --start/--end to choose)\n");
        }
    } else if (opt.have_loop) {
        size_t a = (size_t)(a_s * rate);
        ls = a / 32 * 32;   /* the start on a block (the port starts the loop at a block), the length kept */
        le = (size_t)(b_s * rate) - (a - ls);
    } else {
        ls = (size_t)cand[pick].s;
        le = (size_t)cand[pick].e;
        printf("  the loop found: %.0f%% alike where it joins\n", cand[pick].spec * 100);
    }
    if (le > nm) {
        le = nm;
    }
    total = le;

    /* the level, the limiter, the crossfade into the loop's start before its end */
    {
        float g = (float)pow(10.0, gain / 20);
        for (i = 0; i < total * ch; i++) {
            y[i] *= g;
        }
    }
    limit(y, total, ch, rate);
    {
        size_t n = (size_t)(XFADE * rate), j;
        int c;
        if (le >= n && ls >= n && le - ls > 2 * n) {
            for (j = 0; j < n; j++) {
                float w = (float)(0.5 - 0.5 * cos(M_PI * j / (n - 1)));
                for (c = 0; c < ch; c++) {
                    size_t at = (le - n + j) * ch + c, from = (ls - n + j) * ch + c;
                    y[at] = (1 - w) * y[at] + w * y[from];
                }
            }
        } else if (le >= n) {   /* the loop starts at the very top: the end fades out to the silence before it */
            for (j = 0; j < n; j++) {
                float w = (float)j / (n - 1);
                for (c = 0; c < ch; c++) {
                    y[(le - n + j) * ch + c] *= 1 - w;
                }
            }
        }
    }
    q = malloc(total * ch * sizeof(int16_t));
    if (q == NULL) {
        free(y);
        return 0;
    }
    for (i = 0; i < total * ch; i++) {
        long v = lrintf(y[i] * 32768.0f);
        q[i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
    }
    free(y);
    if (getenv("MVC2_BGM_DUMP") != NULL) {    /* the samples encoded, for testing the encoder */
        FILE* f = u8open(getenv("MVC2_BGM_DUMP"), "wb");
        if (f != NULL) {
            fwrite(q, sizeof(int16_t), total * ch, f);
            fclose(f);
        }
    }
    adx = encode(q, total, ch, rate, ls, le, &size);
    if (adx == NULL) {
        free(q);
        return 0;
    }

    /* the check: decoded as the port does, against what went in */
    {
        int16_t* back = malloc(total * ch * sizeof(int16_t));
        double sig = 0, noise = 0;
        if (back != NULL) {
            adx_decode(adx, back, total, 0);
            for (i = 0; i < total * ch; i++) {
                sig += (double)q[i] * q[i];
                noise += (double)(back[i] - q[i]) * (back[i] - q[i]);
            }
            printf("  decoded as the port does: %.1f dB signal to noise\n", 10 * log10(sig / (noise + 1)));
            free(back);
        }
    }

    out_name(in, out, sizeof out, many);
    {
        FILE* f = u8open(out, "wb");
        if (f == NULL || fwrite(adx, 1, size, f) != size || fclose(f) != 0) {
            fprintf(stderr, "  could not write %s\n", out);
            free(adx);
            free(q);
            return 0;
        }
    }
    fmt_time(t1, sizeof t1, (double)ls / rate);
    fmt_time(t2, sizeof t2, (double)le / rate);
    printf("  -> %s\n     %d Hz, level %+.1f dB, loop %s to %s (%.1f s), %.2f MB\n", out, rate, gain, t1, t2,
           (double)(le - ls) / rate, size / 1e6);

    if (opt.preview) {      /* the seam to hear: 8 s before the loop's end, then on from its start */
        size_t k = (size_t)8 * rate, from = le > k ? le - k : 0, cnt = (le - from) + k;
        int16_t* pv = malloc(cnt * ch * sizeof(int16_t));
        char wav[4300];
        char* dot;
        snprintf(wav, sizeof wav, "%s", out);
        dot = strrchr(wav, '.');
        if (dot != NULL) {
            *dot = 0;
        }
        strcat(wav, "_seam.wav");
        if (pv != NULL) {
            adx_decode(adx, pv, cnt, from);
            if (write_wav(wav, pv, cnt, ch, rate)) {
                printf("     the seam: %s (the join is 8 s in)\n", wav);
            }
            free(pv);
        }
    }
    free(adx);
    free(q);
    return 1;
}

/* ---- arguments ---- */

static int parse_time(const char* s, double* v) {
    char* end;
    double a = strtod(s, &end), b;
    if (end == s) {
        return 0;
    }
    if (*end == ':') {      /* m:ss.sss */
        b = strtod(end + 1, &end);
        a = a * 60 + b;
    }
    *v = a;
    return *end == 0 && a >= 0;
}

static void usage(const char* me) {
    fprintf(stderr,
            "Marvel vs. Capcom 2 (PS Vita port): a stage song (bgm.adx) for the stages added with mods\n\n"
            "usage: %s [options] SONG...\n\n"
            "  SONG               WAV, MP3, FLAC or OGG (M4A, AAC and others: through Windows' own decoders, or\n"
            "                     ffmpeg on Linux and macOS)\n"
            "  -s, --start TIME   where the loop starts (seconds, or m:ss.sss)\n"
            "  -e, --end TIME     where it ends, back to its start (with --start)\n"
            "  -w, --whole        the whole song loops\n"
            "                     (by default the loop is found by itself: the longest part that repeats cleanly)\n"
            "  -o, --output PATH  the file to write (one song), or the folder to write into\n"
            "                     (default: SONG.adx beside the song)\n"
            "  -g, --gain DB      change the level by DB (default: the level of the disc's stage songs)\n"
            "  -r, --rate HZ      the sample rate (default: the highest that keeps the file under 8 MB)\n"
            "  -p, --preview      also write SONG_seam.wav: the loop's join, to hear it\n\n"
            "Then put the file in the stage's folder as bgm.adx: ux0:data/mvc_2/mods/stages/<stage>/bgm.adx\n",
            me);
}

static int run(int argc, char** argv) {
    int i, files = 0, done = 0, have_s = 0, have_e = 0;
    for (i = 1; i < argc; i++) {
        const char* a = argv[i];
        int more = i + 1 < argc;
        if (!strcmp(a, "-h") || !strcmp(a, "--help")) {
            usage(argv[0]);
            return 0;
        } else if ((!strcmp(a, "-s") || !strcmp(a, "--start")) && more) {
            if (!parse_time(argv[++i], &opt.start)) {
                fprintf(stderr, "bad time: %s\n", argv[i]);
                return 2;
            }
            have_s = 1;
        } else if ((!strcmp(a, "-e") || !strcmp(a, "--end")) && more) {
            if (!parse_time(argv[++i], &opt.end)) {
                fprintf(stderr, "bad time: %s\n", argv[i]);
                return 2;
            }
            have_e = 1;
        } else if ((!strcmp(a, "-o") || !strcmp(a, "--output")) && more) {
            opt.output = argv[++i];
        } else if ((!strcmp(a, "-g") || !strcmp(a, "--gain")) && more) {
            opt.gain = atof(argv[++i]);
            opt.have_gain = 1;
        } else if ((!strcmp(a, "-r") || !strcmp(a, "--rate")) && more) {
            opt.rate = atoi(argv[++i]);
            if (opt.rate < 8000 || opt.rate > 48000) {
                fprintf(stderr, "the rate must be 8000 to 48000\n");
                return 2;
            }
        } else if (!strcmp(a, "-w") || !strcmp(a, "--whole")) {
            opt.whole = 1;
        } else if (!strcmp(a, "-p") || !strcmp(a, "--preview")) {
            opt.preview = 1;
        } else if (a[0] == '-' && a[1] != 0) {
            fprintf(stderr, "unknown option: %s\n\n", a);
            usage(argv[0]);
            return 2;
        } else {
            files++;
        }
    }
    if (files == 0) {
        usage(argv[0]);
        return 2;
    }
    if (have_s != have_e) {
        fprintf(stderr, "--start and --end go together\n");
        return 2;
    }
    opt.have_loop = have_s;
    if (opt.have_loop && files > 1) {
        fprintf(stderr, "--start/--end are for one song at a time\n");
        return 2;
    }
    for (i = 1; i < argc; i++) {
        const char* a = argv[i];
        if (a[0] == '-' && a[1] != 0) {
            if (strcmp(a, "-w") && strcmp(a, "--whole") && strcmp(a, "-p") && strcmp(a, "--preview")) {
                i++;
            }
            continue;
        }
        done += convert(a, files > 1);
    }
    if (files > 1) {
        printf("\n%d of %d songs converted.\n", done, files);
    }
    if (done > 0) {
        printf("\nPut each in its stage's folder as bgm.adx: ux0:data/mvc_2/mods/stages/<stage>/bgm.adx\n");
    }
    return done == files ? 0 : 1;
}

/* on Windows the names come as UTF-8 (songs are often named in other scripts), and a song dropped on the program
   opens a console that closes with it: kept open until Enter */
int main(int argc, char** argv) {
    int rc;
#ifdef _WIN32
    int wc, i;
    LPWSTR* w = CommandLineToArgvW(GetCommandLineW(), &wc);
    char** u = calloc((size_t)wc + 1, sizeof(char*));
    SetConsoleOutputCP(CP_UTF8);
    for (i = 0; i < wc; i++) {
        int n = WideCharToMultiByte(CP_UTF8, 0, w[i], -1, NULL, 0, NULL, NULL);
        u[i] = malloc((size_t)n);
        WideCharToMultiByte(CP_UTF8, 0, w[i], -1, u[i], n, NULL, NULL);
    }
    argc = wc;
    argv = u;
#endif
    rc = run(argc, argv);
#ifdef _WIN32
    printf("\nPress Enter to close.");
    fflush(stdout);
    (void)getchar();
#endif
    return rc;
}
