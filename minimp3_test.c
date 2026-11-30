#ifdef MINIMP3_TEST
static int malloc_num = 0, fail_malloc_num = -1;
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
static void *local_malloc(size_t size)
{
    /*printf("%d malloc(%d)\n", malloc_num, (int)size);*/
    if (fail_malloc_num == malloc_num)
        return 0;
    malloc_num++;
    return malloc(size);
}
#define malloc local_malloc
void *local_realloc(void *ptr, size_t new_size)
{
    /*printf("%d realloc(%d)\n", malloc_num, (int)new_size);*/
    if (fail_malloc_num == malloc_num)
        return 0;
    malloc_num++;
    return realloc(ptr, new_size);
}
#define realloc local_realloc
void *local_mmap(void *addr, size_t length, int prot, int flags, int fd, off_t offset)
{
    /*printf("%d mmap(%d)\n", malloc_num, (int)length);*/
    if (fail_malloc_num == malloc_num)
        return MAP_FAILED;
    malloc_num++;
    return mmap(addr, length, prot, flags, fd, offset);
}
#define mmap local_mmap
#endif

/*#define MINIMP3_ONLY_MP3*/
/*#define MINIMP3_ONLY_SIMD*/
/*#define MINIMP3_NONSTANDARD_BUT_LOGICAL*/
#define MINIMP3_IMPLEMENTATION
#define MINIMP3_ALLOW_MONO_STEREO_TRANSITION
#include "minimp3_ex.h"
#include <stdio.h>
#include <math.h>
#include <string.h>
#include <time.h>
#if defined(_MSC_VER)
    #define strcasecmp(str1, str2) _strnicmp(str1, str2, strlen(str2))
#else
    #include <strings.h>
#endif

#define MODE_LOAD     0
#define MODE_LOAD_BUF 1
#define MODE_LOAD_CB  2
#define MODE_ITERATE  3
#define MODE_ITERATE_BUF 4
#define MODE_ITERATE_CB  5
#define MODE_STREAM     6
#define MODE_STREAM_BUF 7
#define MODE_STREAM_CB  8
#define MODE_DETECT     9
#define MODE_DETECT_BUF 10
#define MODE_DETECT_CB  11

static int16_t read16le(const void *p)
{
    const uint8_t *src = (const uint8_t *)p;
    return ((src[0]) << 0) | ((src[1]) << 8);
}

#ifndef MINIMP3_NO_WAV
static char *wav_header(int hz, int ch, int bips, int data_bytes)
{
    static char hdr[] = "RIFFsizeWAVEfmt \x10\0\0\0\1\0ch_hz_abpsbabsdatasize";
    unsigned long nAvgBytesPerSec = bips*ch*hz >> 3;
    unsigned int nBlockAlign      = bips*ch >> 3;

    *(int32_t *)(void*)(hdr + 0x04) = 44 + data_bytes - 8;   /* File size - 8 */
    *(int16_t *)(void*)(hdr + 0x14) = 1;                     /* Integer PCM format */
    *(int16_t *)(void*)(hdr + 0x16) = ch;
    *(int32_t *)(void*)(hdr + 0x18) = hz;
    *(int32_t *)(void*)(hdr + 0x1C) = nAvgBytesPerSec;
    *(int16_t *)(void*)(hdr + 0x20) = nBlockAlign;
    *(int16_t *)(void*)(hdr + 0x22) = bips;
    *(int32_t *)(void*)(hdr + 0x28) = data_bytes;
    return hdr;
}
#endif

static unsigned char *preload(FILE *file, int *data_size)
{
    unsigned char *data;
    *data_size = 0;
    if (!file)
        return 0;
    if (fseek(file, 0, SEEK_END))
        return 0;
    *data_size = (int)ftell(file);
    if (*data_size < 0)
        return 0;
    if (fseek(file, 0, SEEK_SET))
        return 0;
    data = (unsigned char*)malloc(*data_size);
#define FAIL_MEM(data) \
    if (!(data)) \
    { \
        printf("error: not enough memory\n"); \
        exit(1); \
    }
    FAIL_MEM(data);
    if ((int)fread(data, 1, *data_size, file) != *data_size)
        exit(1);
    return data;
}

static int io_num, fail_io_num = -1;
static int wave_out = 0, mode = 0, position = 0, portion = 0, seek_to_byte = 0;

static size_t read_cb(void *buf, size_t size, void *user_data)
{
    /*printf("%d read_cb(%d)\n", io_num, (int)size);*/
    if (fail_io_num == io_num++)
        return -1;
    return fread(buf, 1, size, (FILE*)user_data);
}

static int seek_cb(uint64_t position, void *user_data)
{
    /*printf("%d seek_cb(%d)\n", io_num, (int)position);*/
    if (fail_io_num == io_num++)
        return -1;
    return fseek((FILE*)user_data, position, SEEK_SET);
}

typedef struct
{
    mp3dec_t *mp3d;
    mp3dec_file_info_t *info;
    size_t allocated;
} frames_iterate_data;

static int frames_iterate_cb(void *user_data, const uint8_t *frame, int frame_size, int free_format_bytes, size_t buf_size, uint64_t offset, mp3dec_frame_info_t *info)
{
    frames_iterate_data *d = user_data;
    int samples;
    (void)buf_size;
    (void)offset;
    (void)free_format_bytes;
    d->info->channels = info->channels;
    d->info->hz       = info->hz;
    d->info->layer    = info->layer;
    /*printf("%d %d %d\n", frame_size, (int)offset, info->channels);*/
    if ((d->allocated - d->info->samples*sizeof(mp3d_sample_t)) < MINIMP3_MAX_SAMPLES_PER_FRAME*sizeof(mp3d_sample_t))
    {
        mp3d_sample_t *alloc_buf;
        if (!d->allocated)
            d->allocated = 1024*1024;
        else
            d->allocated *= 2;
        alloc_buf = realloc(d->info->buffer, d->allocated);
        if (!alloc_buf)
            return MP3D_E_MEMORY;
        d->info->buffer = alloc_buf;
    }
    samples = mp3dec_decode_frame(d->mp3d, frame, frame_size, d->info->buffer + d->info->samples, info);
    if (samples)
    {
        d->info->samples += samples*info->channels;
    }
    return 0;
}

static int progress_cb(void *user_data, size_t file_size, uint64_t offset, mp3dec_frame_info_t *info)
{
    (void)user_data;
    (void)file_size;
    (void)offset;
    (void)info;
    return MP3D_E_USER;
}

static void decode_file(const char *input_file_name, const unsigned char *buf_ref, int ref_size, FILE *file_out)
{
    mp3dec_t mp3d;
    int i, res = -1, data_bytes, total_samples = 0, maxdiff = 0;
    int no_std_vec = strstr(input_file_name, "nonstandard") || strstr(input_file_name, "ILL");
    uint8_t *buf = 0;
    double MSE = 0.0, psnr;
    int16_t *buffer;

    mp3dec_io_t io;
    mp3dec_file_info_t info;
    memset(&info, 0, sizeof(info));
    io.read = read_cb;
    io.seek = seek_cb;
    if (MODE_LOAD == mode)
    {
        res = mp3dec_load(&mp3d, input_file_name, &info, 0, 0);
    } else if (MODE_LOAD_BUF == mode)
    {
        int size = 0;
        FILE *file = fopen(input_file_name, "rb");
        uint8_t *buf = preload(file, &size);
        fclose(file);
        res = buf ? mp3dec_load_buf(&mp3d, buf, size, &info, 0, 0) : MP3D_E_IOERROR;
        free(buf);
    } else if (MODE_LOAD_CB == mode)
    {
        uint8_t *io_buf = malloc(MINIMP3_IO_SIZE);
        FILE *file;
        FAIL_MEM(io_buf);
        file = fopen(input_file_name, "rb");
        io.read_data = io.seek_data = file;
        res = file ? mp3dec_load_cb(&mp3d, &io, io_buf, MINIMP3_IO_SIZE, &info, 0, 0) : MP3D_E_IOERROR;
        fclose((FILE*)io.read_data);
        free(io_buf);
    } else if (MODE_ITERATE == mode)
    {
        frames_iterate_data d;
        d.mp3d = &mp3d;
        d.info = &info;
        d.allocated = 0;
        mp3dec_init(&mp3d);
        res = mp3dec_iterate(input_file_name, frames_iterate_cb, &d);
    } else if (MODE_ITERATE_BUF == mode)
    {
        int size = 0;
        FILE *file = fopen(input_file_name, "rb");
        uint8_t *buf = preload(file, &size);
        frames_iterate_data d;
        fclose(file);
        d.mp3d = &mp3d;
        d.info = &info;
        d.allocated = 0;
        mp3dec_init(&mp3d);
        res = buf ? mp3dec_iterate_buf(buf, size, frames_iterate_cb, &d) : MP3D_E_IOERROR;
        free(buf);
    } else if (MODE_ITERATE_CB == mode)
    {
        uint8_t *io_buf = malloc(MINIMP3_IO_SIZE);
        FILE *file;
        frames_iterate_data d;
        FAIL_MEM(io_buf);
        file = fopen(input_file_name, "rb");
        io.read_data = io.seek_data = file;
        d.mp3d = &mp3d;
        d.info = &info;
        d.allocated = 0;
        mp3dec_init(&mp3d);
        res = file ? mp3dec_iterate_cb(&io, io_buf, MINIMP3_IO_SIZE, frames_iterate_cb, &d) : MP3D_E_IOERROR;
        fclose((FILE*)io.read_data);
        free(io_buf);
    } else if (MODE_STREAM == mode || MODE_STREAM_BUF == mode || MODE_STREAM_CB == mode)
    {
        mp3dec_ex_t dec;
        size_t readed;
        int samples, samples_readed = 0;
        if (MODE_STREAM == mode)
        {
            res = mp3dec_ex_open(&dec, input_file_name, (seek_to_byte ? MP3D_SEEK_TO_BYTE : MP3D_SEEK_TO_SAMPLE) | MP3D_ALLOW_MONO_STEREO_TRANSITION);
        } else if (MODE_STREAM_BUF == mode)
        {
            int size = 0;
            FILE *file = fopen(input_file_name, "rb");
            buf = preload(file, &size);
            fclose(file);
            res = buf ? mp3dec_ex_open_buf(&dec, buf, size, (seek_to_byte ? MP3D_SEEK_TO_BYTE : MP3D_SEEK_TO_SAMPLE) | MP3D_ALLOW_MONO_STEREO_TRANSITION) : MP3D_E_IOERROR;
        } else if (MODE_STREAM_CB == mode)
        {
            FILE *file = fopen(input_file_name, "rb");
            io.read_data = io.seek_data = file;
            res = file ? mp3dec_ex_open_cb(&dec, &io, (seek_to_byte ? MP3D_SEEK_TO_BYTE : MP3D_SEEK_TO_SAMPLE) | MP3D_ALLOW_MONO_STEREO_TRANSITION) : MP3D_E_IOERROR;
        }
        if (res)
        {
            printf("error: mp3dec_ex_open()=%d failed\n", res);
            exit(1);
        }
        info.samples = dec.samples;
        info.buffer  = malloc(dec.samples*sizeof(mp3d_sample_t));
        FAIL_MEM(info.buffer);
        info.hz      = dec.info.hz;
        info.layer   = dec.info.layer;
        info.channels = dec.info.channels;
        if (position < 0 && -2 != position)
        {
#ifdef _WIN32
            LARGE_INTEGER t;
            QueryPerformanceCounter(&t);
            srand(t.QuadPart);
#else
            srand(time(0));
#endif
            position = info.samples > 500 ? (uint64_t)(info.samples - 500)*rand()/RAND_MAX : 0;
            printf("info: seek to %d/%d\n", position, (int)info.samples);
        }
        if (position)
        {
            if (-2 == position)
                position = 0;
            if (!seek_to_byte)
            {
                int skip_ref;
                info.samples -= MINIMP3_MIN(info.samples, (size_t)position);
                skip_ref = MINIMP3_MIN((size_t)ref_size, position*sizeof(int16_t));
                buf_ref  += skip_ref;
                ref_size -= skip_ref;
            }
            res = mp3dec_ex_seek(&dec, position);
            if (res)
            {
                printf("error: mp3dec_ex_seek()=%d failed\n", res);
                exit(1);
            }
        }
        if (portion < 0)
        {
            portion = (uint64_t)(info.samples + 150)*rand()/RAND_MAX;
            printf("info: read by %d samples\n", portion);
        }
        if (0 == portion)
            portion = info.samples;
        samples = info.samples, samples_readed = 0;
        while (samples)
        {
            int to_read = MINIMP3_MIN(samples, portion);
            readed = mp3dec_ex_read(&dec, info.buffer + samples_readed, portion);
            samples -= readed;
            samples_readed += readed;
            if (readed != (size_t)to_read)
            {
                if (seek_to_byte && readed < (size_t)to_read)
                    break;
                printf("error: mp3dec_ex_read() readed less than expected, last_error=%d\n", dec.last_error);
                exit(1);
            }
        }
        readed = mp3dec_ex_read(&dec, info.buffer, 1);
        if (readed)
        {
            printf("error: mp3dec_ex_read() readed more than expected, last_error=%d\n", dec.last_error);
            exit(1);
        }
        if (seek_to_byte)
        {
            info.samples = samples_readed;
        }
        mp3dec_ex_close(&dec);
        if (MODE_STREAM_BUF == mode && buf)
            free(buf);
        if (MODE_STREAM_CB == mode)
            fclose((FILE*)io.read_data);
    } else if (MODE_DETECT == mode || MODE_DETECT_BUF == mode || MODE_DETECT_CB == mode)
    {
        if (MODE_DETECT == mode)
        {
            res = mp3dec_detect(input_file_name);
        } else if (MODE_DETECT_BUF == mode)
        {
            int size = 0;
            FILE *file = fopen(input_file_name, "rb");
            buf = preload(file, &size);
            fclose(file);
            res = buf ? mp3dec_detect_buf(buf, size) : MP3D_E_IOERROR;
        } else if (MODE_DETECT_CB == mode)
        {
            uint8_t *io_buf = malloc(MINIMP3_BUF_SIZE);
            FILE *file;
            FAIL_MEM(io_buf);
            file = fopen(input_file_name, "rb");
            io.read_data = io.seek_data = file;
            res = file ? mp3dec_detect_cb(&io, io_buf, MINIMP3_BUF_SIZE) : MP3D_E_IOERROR;
            free(io_buf);
        }
        if (MP3D_E_USER == res)
        {
            printf("info: not an mp3/mpa file\n");
            exit(1);
        } else if (res)
        {
            printf("error: mp3dec_detect*()=%d failed\n", res);
            exit(1);
        }
        printf("info: mp3/mpa file detected\n");
        exit(0);
    } else
    {
        printf("error: unknown mode\n");
        exit(1);
    }
    if (res && MP3D_E_DECODE != res)
    {
        printf("error: read function failed, code=%d\n", res);
        exit(1);
    }
#ifdef MINIMP3_FLOAT_OUTPUT
    buffer = malloc(info.samples*sizeof(int16_t));
    FAIL_MEM(buffer);
    mp3dec_f32_to_s16(info.buffer, buffer, info.samples);
    free(info.buffer);
#else
    buffer = info.buffer;
#endif
#ifndef MINIMP3_NO_WAV
    if (wave_out && file_out)
        fwrite(wav_header(0, 0, 0, 0), 1, 44, file_out);
#endif
    total_samples += info.samples;
    if (buf_ref)
    {
        size_t ref_samples = ref_size/2;
        int len_match = ref_samples == info.samples;
        int relaxed_len_match = len_match || (ref_samples + 1152) == info.samples || (ref_samples + 2304) == info.samples;
        int seek_len_match = (ref_samples <= info.samples) || (ref_samples + 2304) >= info.samples;
        int max_samples;
        if ((((!relaxed_len_match && MODE_STREAM != mode && MODE_STREAM_BUF != mode && MODE_STREAM_CB != mode) || !seek_len_match) && (3 == info.layer || 0 == info.layer) && !no_std_vec) || (no_std_vec && !len_match))
        {   /* some standard vectors are for some reason a little shorter */
            printf("error: reference and produced number of samples do not match (%d/%d)\n", (int)ref_samples, (int)info.samples);
            exit(1);
        }
        max_samples = MINIMP3_MIN(ref_samples, info.samples);
        for (i = 0; i < max_samples; i++)
        {
            int MSEtemp = abs((int)buffer[i] - (int)(int16_t)read16le(&buf_ref[i*sizeof(int16_t)]));
            if (MSEtemp > maxdiff)
                maxdiff = MSEtemp;
            MSE += (float)MSEtemp*(float)MSEtemp;
        }
    }
    if (file_out)
        fwrite(buffer, info.samples, sizeof(int16_t), file_out);
    if (buffer)
        free(buffer);

#ifndef LIBFUZZER
    MSE /= total_samples ? total_samples : 1;
    if (0 == MSE)
        psnr = 99.0;
    else
        psnr = 10.0*log10(((double)0x7fff*0x7fff)/MSE);
    printf("rate=%d samples=%d max_diff=%d PSNR=%f\n", info.hz, total_samples, maxdiff, psnr);
    if (psnr < 96)
    {
        printf("error: PSNR compliance failed\n");
        exit(1);
    }
#endif
#ifndef MINIMP3_NO_WAV
    if (wave_out && file_out)
    {
        data_bytes = ftell(file_out) - 44;
        rewind(file_out);
        fwrite(wav_header(info.hz, info.channels, 16, data_bytes), 1, 44, file_out);
    }
#endif
}

static int count_frames(const uint8_t *buf, int size)
{
    mp3dec_t dec;
    mp3dec_frame_info_t info;
    int pos = 0, n = 0;
    mp3dec_init(&dec);
    while (pos < size && n < 16)
    {
        memset(&info, 0, sizeof(info));
        mp3dec_decode_frame(&dec, buf + pos, size - pos, 0, &info);
        if (!info.frame_bytes)
            break;
        pos += info.frame_bytes;
        n++;
    }
    return n;
}

/* MPEG-1 Layer III scfsi (scalefactor selection information) self-tests:
   granule 1 of a channel may reuse the scalefactors of granule 0 instead of
   retransmitting them (ISO 11172-3, 2.4.2.7). The tests below cover the whole
   path from scalefactor reading to PCM output, with expectations derived from
   the bitstream contract rather than from the implementation:
   1. L3_read_scalefactors(): reuse and re-read pick the right source per scfsi
      group and consume exactly the re-read groups' bits, so the following
      main data is interpreted from the correct bit position.
   2. L3_read_side_info(): scfsi bits are distributed to the second granule of
      each channel, and a short/mixed block in granule 0 voids the reuse for
      that channel (window organization change).
   3. L3_decode_scalefactors(): reused groups reproduce granule 0 scalefactors
      exactly, while granule-local preflag/scalefac_scale still apply on top.
   4. Full frames: a frame whose granule 1 reuses scalefactors must decode to
      bit-identical PCM as the same frame with the scalefactors explicitly
      retransmitted (synthesis rounding is identical for both, so any mismatch
      is a reuse/bit-position error, not a numerical one); a one-scalefactor
      change must change the PCM, so the equality cannot be vacuous. */
#define SCFSI_CHECK(c) if (!(c)) { printf("scfsi self-test failed, line=%d\n", __LINE__); exit(1); }

/* MSB-first bit writer for synthetic bitstreams/frames (matches get_bits()). */
typedef struct
{
    uint8_t *buf; /* must be zeroed by the caller */
    int pos;      /* in bits */
} scfsi_bitw_t;

static void scfsi_put_bits(scfsi_bitw_t *w, unsigned value, int nbits)
{
    int i;
    for (i = nbits - 1; i >= 0; i--)
    {
        if ((value >> i) & 1)
            w->buf[w->pos >> 3] |= (uint8_t)(1 << (7 - (w->pos & 7)));
        w->pos++;
    }
}

/* Number of scalefactors per scfsi group (ISO 11172-3, 2.4.2.7). */
static const int scfsi_groups_long[4]  = { 6, 5, 5, 5 };  /* 21 long-window sfb */
static const int scfsi_groups_short[4] = { 9, 9, 6, 12 }; /* 12 short-window sfb x 3 */

/* Deterministic nontrivial 2-bit scalefactor pattern, distinct per channel. */
static int scfsi_value(int ch, int sfb)
{
    return (sfb*5 + ch*2 + 1) & 3;
}

/* Bits occupied by the scalefactors of the selected groups;
   scalefac_compress 9 below gives two bits per scalefactor in all groups. */
static int scfsi_coded_scf_bits(int group_mask, int short_block)
{
    const int *groups = short_block ? scfsi_groups_short : scfsi_groups_long;
    int g, n = 0;
    for (g = 0; g < 4; g++)
        if (group_mask & (8 >> g)) /* scfsi bit 3 (first transmitted) <-> group 0 */
            n += groups[g];
    return n*2;
}

/* Writes the 59-bit MPEG-1 per-granule side info. block_type 0 means a long
   block (window_switching_flag clear). */
static void scfsi_put_side_info_granule(scfsi_bitw_t *w, int block_type, int mixed_block, int part_23_length)
{
    scfsi_put_bits(w, (unsigned)part_23_length, 12);
    scfsi_put_bits(w, 2, 9);   /* big_values: two pairs = four coefficients */
    scfsi_put_bits(w, 208, 8); /* global_gain: nonzero PCM without clipping */
    scfsi_put_bits(w, 9, 4);   /* scalefac_compress: two bits per scalefactor */
    if (block_type)
    {
        scfsi_put_bits(w, 1, 1); /* window_switching_flag */
        scfsi_put_bits(w, (unsigned)block_type, 2);
        scfsi_put_bits(w, (unsigned)mixed_block, 1);
        scfsi_put_bits(w, 1, 5); /* table_select[0] = 1 */
        scfsi_put_bits(w, 0, 5); /* table_select[1] */
        scfsi_put_bits(w, 0, 9); /* subblock_gain[0..2] */
    } else
    {
        scfsi_put_bits(w, 0, 1); /* window_switching_flag */
        scfsi_put_bits(w, 1, 5); /* table_select[0] = 1 */
        scfsi_put_bits(w, 0, 5); /* table_select[1] */
        scfsi_put_bits(w, 0, 5); /* table_select[2] */
        scfsi_put_bits(w, 0, 4); /* region_count[0] */
        scfsi_put_bits(w, 0, 3); /* region_count[1] */
    }
    scfsi_put_bits(w, 0, 1); /* preflag */
    scfsi_put_bits(w, 0, 1); /* scalefac_scale */
    scfsi_put_bits(w, 0, 1); /* count1_table_select */
}

/* Writes the scalefactors of the selected groups followed by the Huffman
   big-value data of one granule/channel. The Huffman part uses table 1:
   "000"+sign+sign = (1,1), "001"+sign = (1,0), "01"+sign = (0,1); sign 0 is
   positive, so channel 0 takes 8 bits and channel 1 takes 9 bits. */
static void scfsi_put_main_data(scfsi_bitw_t *w, int ch, int group_mask, int short_block, int scf_delta)
{
    const int *groups = short_block ? scfsi_groups_short : scfsi_groups_long;
    int sfb = 0, g, k;
    for (g = 0; g < 4; g++)
    {
        for (k = 0; k < groups[g]; k++, sfb++)
        {
            if (group_mask & (8 >> g))
            {
                int v = scfsi_value(ch, sfb);
                if (scf_delta && !sfb)
                    v = (v + scf_delta) & 3;
                scfsi_put_bits(w, (unsigned)v, 2);
            }
        }
    }
    if (!ch)
    {
        scfsi_put_bits(w, 0, 3); scfsi_put_bits(w, 0, 1); scfsi_put_bits(w, 0, 1); /* (1,1) */
        scfsi_put_bits(w, 1, 2); scfsi_put_bits(w, 0, 1);                          /* (0,1) */
    } else
    {
        scfsi_put_bits(w, 1, 3); scfsi_put_bits(w, 0, 1);                          /* (1,0) */
        scfsi_put_bits(w, 0, 3); scfsi_put_bits(w, 0, 1); scfsi_put_bits(w, 0, 1); /* (1,1) */
    }
}

#define SCFSI_FRAME_BYTES 418 /* MPEG-1 L3, 128 kbps, 44.1 kHz, padding bit set */

typedef struct
{
    int scfsi[2];       /* scfsi bits written to the side info, per channel */
    int gr0_short_ch0;  /* granule 0 of channel 0 uses a short block */
    int gr1_mask[2];    /* scf groups present in granule-1 main data (bit 3-g <-> group g) */
    int gr1_scf_delta;  /* perturbation of granule-1 ch0 first scalefactor (negative control) */
} scfsi_frame_cfg_t;

static void scfsi_build_frame(uint8_t *f, const scfsi_frame_cfg_t *cfg)
{
    scfsi_bitw_t w;
    int ch, gr, short_block, mask, part_23[2][2], start;
    memset(f, 0, SCFSI_FRAME_BYTES);
    f[0] = 0xff; f[1] = 0xfb; f[2] = 0x92; f[3] = 0x00; /* MPEG-1 L3 stereo, no CRC */
    for (gr = 0; gr < 2; gr++)
        for (ch = 0; ch < 2; ch++)
        {
            short_block = (0 == gr && 0 == ch) ? cfg->gr0_short_ch0 : 0;
            mask = (0 == gr) ? 0xF : cfg->gr1_mask[ch];
            part_23[gr][ch] = scfsi_coded_scf_bits(mask, short_block) + (0 == ch ? 8 : 9);
        }
    w.buf = f + 4; w.pos = 0;
    scfsi_put_bits(&w, 0, 9); /* main_data_begin: main data starts in this frame */
    scfsi_put_bits(&w, 0, 3); /* private_bits */
    scfsi_put_bits(&w, (unsigned)cfg->scfsi[0], 4);
    scfsi_put_bits(&w, (unsigned)cfg->scfsi[1], 4);
    for (gr = 0; gr < 2; gr++)
        for (ch = 0; ch < 2; ch++)
            scfsi_put_side_info_granule(&w, (0 == gr && 0 == ch && cfg->gr0_short_ch0) ? 2 : 0, 0, part_23[gr][ch]);
    SCFSI_CHECK(256 == w.pos); /* MPEG-1 stereo side info is exactly 32 bytes */
    w.buf = f + 36; w.pos = 0;
    for (gr = 0; gr < 2; gr++)
        for (ch = 0; ch < 2; ch++)
        {
            short_block = (0 == gr && 0 == ch) ? cfg->gr0_short_ch0 : 0;
            mask = (0 == gr) ? 0xF : cfg->gr1_mask[ch];
            start = w.pos;
            scfsi_put_main_data(&w, ch, mask, short_block, (1 == gr && 0 == ch) ? cfg->gr1_scf_delta : 0);
            SCFSI_CHECK(part_23[gr][ch] == w.pos - start); /* side info matches main data */
        }
}

static void scfsi_decode_frame(const uint8_t *frame, mp3d_sample_t *pcm)
{
    mp3dec_t dec;
    mp3dec_frame_info_t info;
    mp3dec_init(&dec);
    memset(&info, 0, sizeof(info));
    SCFSI_CHECK(1152 == mp3dec_decode_frame(&dec, frame, SCFSI_FRAME_BYTES, pcm, &info));
    SCFSI_CHECK(2 == info.channels && 44100 == info.hz && 3 == info.layer);
}

static void self_test_scfsi(void)
{
    {
        /* L3_read_scalefactors(): reuse and re-read pick the right source per
           scfsi group and consume exactly the re-read groups' bits. */
        uint8_t buf[8];
        uint8_t scf[16], ist[8];
        uint8_t sizes[4] = { 2, 3, 0, 2 }; /* group 2 has zero bit width */
        uint8_t counts[4] = { 2, 2, 2, 2 };
        static const uint8_t expect0[8] = { 1, 2, 5, 3, 0, 0, 0, 3 };
        static const uint8_t expect1[8] = { 3, 0, 5, 3, 0, 0, 0, 3 };
        bs_t bs;
        scfsi_bitw_t w;

        memset(buf, 0, sizeof(buf));
        w.buf = buf; w.pos = 0;
        /* granule 0: all four groups coded (14 bits) */
        scfsi_put_bits(&w, 1, 2); scfsi_put_bits(&w, 2, 2); /* group 0 */
        scfsi_put_bits(&w, 5, 3); scfsi_put_bits(&w, 3, 3); /* group 1 */
        /* group 2 has zero bit width: nothing is written */
        scfsi_put_bits(&w, 0, 2); scfsi_put_bits(&w, 3, 2); /* group 3 */
        /* granule 1: only group 0 coded (4 bits) */
        scfsi_put_bits(&w, 3, 2); scfsi_put_bits(&w, 0, 2);

        bs_init(&bs, buf, sizeof(buf));
        memset(ist, 0xAA, sizeof(ist));
        memset(scf, 0xAA, sizeof(scf));

        /* scfsi=0: everything is read from the stream and remembered */
        L3_read_scalefactors(scf, ist, sizes, counts, &bs, 0);
        SCFSI_CHECK(14 == bs.pos);
        SCFSI_CHECK(0 == memcmp(scf, expect0, 8));
        SCFSI_CHECK(0 == memcmp(ist, expect0, 8));
        SCFSI_CHECK(0 == scf[8] && 0 == scf[9] && 0 == scf[10]); /* tail zeroed */

        /* scfsi=0b0101: groups 1 and 3 are reused from granule 0 and cost no
           bits; groups 0 and 2 are re-read (group 2 has zero width) */
        L3_read_scalefactors(scf, ist, sizes, counts, &bs, 5);
        SCFSI_CHECK(18 == bs.pos); /* only the 4 bits of group 0 were consumed */
        SCFSI_CHECK(0 == memcmp(scf, expect1, 8));
        SCFSI_CHECK(0 == memcmp(ist, expect1, 8));

        /* scfsi=0b1111: everything reused, stream position untouched */
        L3_read_scalefactors(scf, ist, sizes, counts, &bs, 15);
        SCFSI_CHECK(18 == bs.pos);
        SCFSI_CHECK(0 == memcmp(scf, expect1, 8));
    }

    {
        /* ist_pos marks an all-ones scalefactor as -1 only on the MPEG-2
           intensity-stereo path (negative scfsi); MPEG-1 keeps it literal */
        uint8_t buf[1];
        uint8_t scf[8], ist[2];
        uint8_t sizes[4] = { 2, 0, 0, 0 };
        uint8_t counts[4] = { 2, 0, 0, 0 };
        bs_t bs;

        buf[0] = 0xD0; /* "11","01": values 3 and 1 */
        bs_init(&bs, buf, sizeof(buf));
        memset(ist, 0, sizeof(ist));
        L3_read_scalefactors(scf, ist, sizes, counts, &bs, -16);
        SCFSI_CHECK(4 == bs.pos);
        SCFSI_CHECK(3 == scf[0] && 1 == scf[1]);
        SCFSI_CHECK(255 == ist[0] && 1 == ist[1]); /* 3 = all-ones in 2 bits */

        bs.pos = 0;
        memset(ist, 0, sizeof(ist));
        L3_read_scalefactors(scf, ist, sizes, counts, &bs, 0);
        SCFSI_CHECK(3 == ist[0] && 1 == ist[1]);
    }

    {
        /* L3_read_side_info(): scfsi distribution to the second granule of
           each channel, and the window-switching interaction */
        static const uint8_t hdr_st[4]   = { 0xff, 0xfb, 0x92, 0x00 }; /* MPEG-1 L3 stereo */
        static const uint8_t hdr_mono[4] = { 0xff, 0xfb, 0x90, 0xc0 }; /* MPEG-1 L3 mono */
        static const struct { int block_type, mixed, scfsi_gr1, n_long, n_short; } wcases[] = {
            { 0, 0, 0xF, 22, 0  }, /* long block: scfsi passes through */
            { 1, 0, 0xF, 22, 0  }, /* start block: scfsi passes through */
            { 2, 0, 0x0, 0,  39 }, /* short block: scfsi is voided */
            { 2, 1, 0x0, 8,  30 }, /* mixed block: scfsi is voided */
            { 3, 0, 0xF, 22, 0  }  /* stop block: scfsi passes through */
        };
        uint8_t buf[64];
        L3_gr_info_t gr[4];
        bs_t bs;
        scfsi_bitw_t w;
        int i, ret;

        memset(buf, 0, sizeof(buf));
        w.buf = buf; w.pos = 0;
        scfsi_put_bits(&w, 7, 9);  /* main_data_begin */
        scfsi_put_bits(&w, 0, 3);  /* private_bits */
        scfsi_put_bits(&w, 5, 4);  /* scfsi[ch0] = 0b0101 */
        scfsi_put_bits(&w, 10, 4); /* scfsi[ch1] = 0b1010 */
        for (i = 0; i < 4; i++)
            scfsi_put_side_info_granule(&w, 0, 0, 50 + i);
        SCFSI_CHECK(256 == w.pos); /* 32-byte MPEG-1 stereo side info */
        bs_init(&bs, buf, sizeof(buf));
        memset(gr, 0, sizeof(gr));
        ret = L3_read_side_info(&bs, gr, hdr_st);
        SCFSI_CHECK(7 == ret);
        /* scfsi is a second-granule-only mechanism: granule 0 always reads */
        SCFSI_CHECK(0 == gr[0].scfsi && 0 == gr[1].scfsi);
        SCFSI_CHECK(5 == gr[2].scfsi && 10 == gr[3].scfsi); /* per-channel values */
        SCFSI_CHECK(50 == gr[0].part_23_length && 51 == gr[1].part_23_length);
        SCFSI_CHECK(52 == gr[2].part_23_length && 53 == gr[3].part_23_length);
        SCFSI_CHECK(22 == gr[0].n_long_sfb && 0 == gr[0].n_short_sfb);

        for (i = 0; i < 5; i++)
        {   /* a short/mixed block in granule 0 voids scfsi for that channel */
            memset(buf, 0, sizeof(buf));
            w.buf = buf; w.pos = 0;
            scfsi_put_bits(&w, 0, 9);
            scfsi_put_bits(&w, 0, 3);
            scfsi_put_bits(&w, 0xF, 4); /* scfsi[ch0] */
            scfsi_put_bits(&w, 0xF, 4); /* scfsi[ch1] */
            scfsi_put_side_info_granule(&w, wcases[i].block_type, wcases[i].mixed, 8);
            scfsi_put_side_info_granule(&w, 0, 0, 8); /* ch1 granule 0: long */
            scfsi_put_side_info_granule(&w, 0, 0, 8);
            scfsi_put_side_info_granule(&w, 0, 0, 8);
            bs_init(&bs, buf, sizeof(buf));
            memset(gr, 0, sizeof(gr));
            ret = L3_read_side_info(&bs, gr, hdr_st);
            SCFSI_CHECK(0 == ret);
            SCFSI_CHECK(wcases[i].scfsi_gr1 == gr[2].scfsi); /* ch0 granule 1 */
            SCFSI_CHECK(0xF == gr[3].scfsi);                 /* ch1 stays reusable */
            SCFSI_CHECK(wcases[i].n_long == gr[0].n_long_sfb);
            SCFSI_CHECK(wcases[i].n_short == gr[0].n_short_sfb);
        }

        memset(buf, 0, sizeof(buf));
        w.buf = buf; w.pos = 0;
        scfsi_put_bits(&w, 0, 9); /* main_data_begin */
        scfsi_put_bits(&w, 0, 5); /* private_bits (mono) */
        scfsi_put_bits(&w, 9, 4); /* scfsi = 0b1001 */
        scfsi_put_side_info_granule(&w, 0, 0, 8);
        scfsi_put_side_info_granule(&w, 0, 0, 8);
        SCFSI_CHECK(136 == w.pos); /* 17-byte MPEG-1 mono side info */
        bs_init(&bs, buf, sizeof(buf));
        memset(gr, 0, sizeof(gr));
        ret = L3_read_side_info(&bs, gr, hdr_mono);
        SCFSI_CHECK(0 == ret);
        SCFSI_CHECK(0 == gr[0].scfsi && 9 == gr[1].scfsi);
    }

    {
        /* L3_decode_scalefactors(): two MPEG-1 granules of one channel, where
           granule 1 reuses two scfsi groups and re-reads the other two */
        static const uint8_t hdr[4] = { 0xff, 0xfb, 0x92, 0x00 };
        static const int preamp[10] = { 1, 1, 1, 1, 2, 2, 3, 3, 3, 2 }; /* ISO pretab */
        L3_gr_info_t gr;
        uint8_t ist[39];
        float scf0[40], scf1[40];
        uint8_t buf[16];
        bs_t bs;
        scfsi_bitw_t w;
        int i;
        double got, expect;

        memset(buf, 0, sizeof(buf));
        w.buf = buf; w.pos = 0;
        for (i = 0; i < 21; i++)
            scfsi_put_bits(&w, (unsigned)scfsi_value(0, i), 2); /* granule 0: 21 scf */
        for (i = 0; i < 6; i++)
            scfsi_put_bits(&w, (unsigned)((i + 2) & 3), 2);     /* granule 1: group 0 */
        for (i = 16; i < 21; i++)
            scfsi_put_bits(&w, (unsigned)((i + 2) & 3), 2);     /* granule 1: group 3 */

        memset(&gr, 0, sizeof(gr));
        gr.scalefac_compress = 9; /* two bits per scalefactor in all four groups */
        gr.global_gain = 208;
        gr.n_long_sfb = 22;

        bs_init(&bs, buf, sizeof(buf));
        memset(ist, 0, sizeof(ist));
        gr.scfsi = 0;
        L3_decode_scalefactors(hdr, ist, &bs, &gr, scf0, 0);
        SCFSI_CHECK(42 == bs.pos); /* 21 scalefactors x 2 bits */

        gr.scfsi = 6; /* 0b0110: reuse groups 1,2; re-read groups 0,3 */
        L3_decode_scalefactors(hdr, ist, &bs, &gr, scf1, 0);
        SCFSI_CHECK(42 + 22 == bs.pos); /* only the 11 re-read scalefactors cost bits */

        for (i = 6; i < 16; i++)
            SCFSI_CHECK(scf1[i] == scf0[i]); /* reused groups: identical spectrum */
        for (i = 0; i < 6; i++)
            SCFSI_CHECK(scf1[i] != scf0[i]); /* re-read groups: new values */
        for (i = 16; i < 21; i++)
            SCFSI_CHECK(scf1[i] != scf0[i]);
        /* ist_pos records the source granule of each group: re-read groups are
           updated, reused groups still hold the granule 0 values */
        for (i = 0; i < 6; i++)
            SCFSI_CHECK(((i + 2) & 3) == ist[i]);
        for (i = 6; i < 16; i++)
            SCFSI_CHECK(scfsi_value(0, i) == ist[i]);
        for (i = 16; i < 21; i++)
            SCFSI_CHECK(((i + 2) & 3) == ist[i]);
        /* one scalefactor step is sqrt(2) at scalefac_scale 0 (ISO 11172-3) */
        got = (double)scf1[0]/(double)scf1[1]; /* iscf 2 vs 3 */
        SCFSI_CHECK(fabs(got - sqrt(2.0)) < 1e-4);

        /* granule-local adjustments apply on top of the reused scalefactors */
        bs.pos = 0;
        memset(ist, 0, sizeof(ist));
        gr.scfsi = 0;
        L3_decode_scalefactors(hdr, ist, &bs, &gr, scf0, 0);
        gr.scfsi = 15;  /* reuse all four groups */
        gr.preflag = 1; /* pretab is added to the reused values (sfb 11..20) */
        L3_decode_scalefactors(hdr, ist, &bs, &gr, scf1, 0);
        SCFSI_CHECK(42 == bs.pos); /* the reuse itself consumed no bits */
        for (i = 0; i < 21; i++)
        {
            expect = (double)scf0[i];
            if (i >= 11)
                expect *= pow(2.0, -0.5*preamp[i - 11]);
            SCFSI_CHECK(fabs((double)scf1[i] - expect) <= 1e-4*(expect + 1e-9));
        }
        /* scalefac_scale doubles the step of the reused scalefactors */
        gr.preflag = 0;
        gr.scalefac_scale = 1;
        L3_decode_scalefactors(hdr, ist, &bs, &gr, scf1, 0);
        for (i = 0; i < 21; i++)
        {
            expect = (double)scf0[i]*pow(2.0, -0.5*scfsi_value(0, i));
            SCFSI_CHECK(fabs((double)scf1[i] - expect) <= 1e-4*(expect + 1e-9));
        }
    }

    {
        /* Full frames: scfsi reuse vs explicit retransmission must give
           bit-identical PCM; local bit consumption and per-channel spectra
           are both exercised by the different granule-1 layouts */
        scfsi_frame_cfg_t cfg;
        uint8_t frame[SCFSI_FRAME_BYTES];
        mp3d_sample_t pcm_ref[MINIMP3_MAX_SAMPLES_PER_FRAME], pcm_dup[MINIMP3_MAX_SAMPLES_PER_FRAME];
        mp3d_sample_t pcm_reuse[MINIMP3_MAX_SAMPLES_PER_FRAME], pcm_alt[MINIMP3_MAX_SAMPLES_PER_FRAME];
        mp3d_sample_t pcm_short[MINIMP3_MAX_SAMPLES_PER_FRAME], pcm_short0[MINIMP3_MAX_SAMPLES_PER_FRAME];
        int i, nonzero = 0;

        memset(&cfg, 0, sizeof(cfg));
        cfg.gr1_mask[0] = cfg.gr1_mask[1] = 0xF;

        /* reference: granule 1 re-reads all scalefactors explicitly */
        scfsi_build_frame(frame, &cfg);
        scfsi_decode_frame(frame, pcm_ref);
        scfsi_decode_frame(frame, pcm_dup);
        SCFSI_CHECK(0 == memcmp(pcm_ref, pcm_dup, sizeof(pcm_ref))); /* deterministic */
        for (i = 0; i < (int)(sizeof(pcm_ref)/sizeof(pcm_ref[0])); i++)
            if (pcm_ref[i] != 0)
                nonzero = 1;
        SCFSI_CHECK(nonzero); /* the synthetic spectrum reaches non-silent PCM */

        /* granule 1 reuses granule 0 scalefactors via scfsi (ch0: all groups,
           ch1: groups 0 and 2), so its main data sits at correspondingly
           earlier bit positions; the decoded PCM must be bit-identical */
        cfg.scfsi[0] = 0xF; cfg.scfsi[1] = 0xA;
        cfg.gr1_mask[0] = 0x0; cfg.gr1_mask[1] = 0x5;
        scfsi_build_frame(frame, &cfg);
        scfsi_decode_frame(frame, pcm_reuse);
        SCFSI_CHECK(0 == memcmp(pcm_ref, pcm_reuse, sizeof(pcm_ref)));

        /* negative control: the same frame with one granule-1 scalefactor
           changed must change the PCM, so the equality above is not vacuous */
        cfg.scfsi[0] = 0; cfg.scfsi[1] = 0;
        cfg.gr1_mask[0] = 0xF; cfg.gr1_mask[1] = 0xF;
        cfg.gr1_scf_delta = 1;
        scfsi_build_frame(frame, &cfg);
        scfsi_decode_frame(frame, pcm_alt);
        SCFSI_CHECK(0 != memcmp(pcm_ref, pcm_alt, sizeof(pcm_ref)));

        /* window organization change: a short block in granule 0 voids scfsi
           for that channel, so granule 1 re-reads all scalefactors regardless
           of the scfsi bits present in the side info */
        cfg.gr1_scf_delta = 0;
        cfg.gr0_short_ch0 = 1;
        cfg.scfsi[0] = 0xF;
        scfsi_build_frame(frame, &cfg);
        scfsi_decode_frame(frame, pcm_short);
        cfg.scfsi[0] = 0;
        scfsi_build_frame(frame, &cfg);
        scfsi_decode_frame(frame, pcm_short0);
        SCFSI_CHECK(0 == memcmp(pcm_short, pcm_short0, sizeof(pcm_short)));
        SCFSI_CHECK(0 != memcmp(pcm_ref, pcm_short, sizeof(pcm_ref))); /* short block really decoded */
    }
}
#undef SCFSI_CHECK

static int self_test(const char *input_file_name)
{
    int ret, size = 0;
    mp3dec_t mp3d;
    mp3dec_ex_t dec;
    mp3dec_frame_info_t frame_info;
    mp3dec_file_info_t finfo;
    mp3dec_io_t io;
    FILE *file = fopen(input_file_name, "rb");
    uint8_t *buf = preload(file, &size);
    int samples;
    mp3d_sample_t sample;
    size_t readed;

    fclose(file);
    samples = mp3dec_decode_frame(&mp3d, buf, size, 0, &frame_info);
#define ASSERT(c) if (!(c)) { printf("failed, line=%d\n", __LINE__); exit(1); }
    ASSERT(1152 == samples);

    {
        /* Regression: compile as C11 with -fsanitize=shift to catch signed-shift UB. */
        static const struct { uint8_t bytes[4]; uint32_t value; } tags[] = {
            { { 0x7f, 0xff, 0xff, 0xff }, 0x7fffffffu },
            { { 0x80, 0x00, 0x00, 0x00 }, 0x80000000u },
            { { 0x89, 0xab, 0xcd, 0xef }, 0x89abcdefu },
            { { 0xff, 0xff, 0xff, 0xff }, 0xffffffffu }
        };
        uint8_t ape[33] = { 0 };
        uint8_t frame[417] = { 0xff, 0xfb, 0x90, 0xc0 }; /* MPEG-1 Layer III, mono. */
        size_t i, j;
        memcpy(ape + 1, "APETAGEX", 8);
        frame[28] = 1; /* FRAMES_FLAG */
        for (i = 0; i < sizeof(tags)/sizeof(tags[0]); i++)
        {
            size_t remaining = sizeof(ape);
            uint32_t frames = 0;
            int delay, padding;
            for (j = 0; j < 4; j++)
                ape[13 + j] = tags[i].bytes[3 - j]; /* APEv2 size is little-endian. */
            mp3dec_skip_id3v1(ape, &remaining);
            ASSERT(1 == remaining);
            memcpy(frame + 29, tags[i].bytes, 4); /* Xing/Info frame count is big-endian. */
            for (j = 0; j < 2; j++)
            {
                memcpy(frame + 21, j ? "Info" : "Xing", 4);
                ret = mp3dec_check_vbrtag(frame, sizeof(frame), &frames, &delay, &padding);
                ASSERT(1 == ret && tags[i].value == frames);
                ASSERT(0 == delay && 0 == padding);
            }
        }
    }

    {
        /* mp3d_match_frame() must accept a zero-padded or ID3v1 tail as end-of-stream, but must not be fooled by a single zero byte
           of a genuine frame header nor truncate on a random "TAG". */
        static const uint8_t fh[4] = { 0xff, 0xfb, 0x92, 0x00 }; /* MPEG-1 Layer III, 128 kbps, 44.1 kHz, stereo; 4th byte is zero */
        uint8_t s[2 * 418 + 128];
        int fsz = hdr_frame_bytes(fh, 0) + hdr_padding(fh);
        ASSERT(418 == fsz);
#define TWO_FRAMES() do { memset(s, 0xa5, sizeof(s)); memcpy(s, fh, 4); memcpy(s + fsz, fh, 4); } while (0)
        TWO_FRAMES();
        ASSERT(1 == mp3d_match_frame(s, 2 * fsz, fsz));            /* two matching frames, exact fit */
        memset(s + 2 * fsz, 0, 4);
        ASSERT(1 == mp3d_match_frame(s, 2 * fsz + 4, fsz));         /* zero padding after the last frame */
        TWO_FRAMES();
        memcpy(s + 2 * fsz, "TAG", 3);                              /* real ID3v1: 'TAG' + space-padded fields */
        ASSERT(1 == mp3d_match_frame(s, 2 * fsz + 128, fsz));
        TWO_FRAMES();
        ASSERT(0 == mp3d_match_frame(s, 2 * fsz + 4, fsz));         /* garbage tail: must resync, not truncate */
        memcpy(s + 2 * fsz, "TAG", 3);
        ASSERT(0 == mp3d_match_frame(s, 2 * fsz + 103, fsz));       /* "TAG" that is not a trailing 128-byte tag */
#undef TWO_FRAMES
    }

    {
        /* A stream shorter than MAX_FRAME_SYNC_MATCHES must decode all of its frames when it ends in padding (A, C)
           or in an ID3v1 tag (B). */
        static const uint8_t h128[4] = { 0xff, 0xfb, 0x92, 0x00 }; /* MPEG-1 L3, 128 kbps, 44.1 kHz, stereo, padding */
        static const uint8_t h64[4]  = { 0xff, 0xfb, 0x50, 0x00 }; /* MPEG-1 L3,  64 kbps: makes the stream VBR      */
        uint8_t sb[6 * 512 + 128];
        int s128 = hdr_frame_bytes(h128, 0) + hdr_padding(h128);
        int s64  = hdr_frame_bytes(h64, 0) + hdr_padding(h64);
        ASSERT(418 == s128 && 208 == s64);
        memset(sb, 0xa5, sizeof(sb));
        memcpy(sb, h128, 4); memcpy(sb + s128, h128, 4);
        memcpy(sb + 2 * s128, h128, 4); memcpy(sb + 3 * s128, h128, 4);
        memset(sb + 4 * s128, 0, 4);
        ASSERT(4 == count_frames(sb, 4 * s128 + 4));               /* A: zero padding after the last frame */
        memcpy(sb + 4 * s128, "TAG", 3); memset(sb + 4 * s128 + 3, ' ', 125);
        ASSERT(4 == count_frames(sb, 4 * s128 + 128));             /* B: real ID3v1 tail (space-padded)    */
        memset(sb, 0xa5, sizeof(sb));
        memcpy(sb, h128, 4); memcpy(sb + s128, h64, 4);
        memcpy(sb + s128 + s64, h128, 4); memcpy(sb + 2 * s128 + s64, h64, 4);
        memset(sb + 2 * s128 + 2 * s64, 0, 4);
        ASSERT(4 == count_frames(sb, 2 * s128 + 2 * s64 + 4));     /* C: VBR stream with a padded tail     */
    }

    ret = mp3dec_detect_buf(0, size);
    ASSERT(MP3D_E_PARAM == ret);
    ret = mp3dec_detect_buf(buf, (size_t)-1);
    ASSERT(MP3D_E_PARAM == ret);

    ret = mp3dec_load_buf(0, buf, size, &finfo, 0, 0);
    ASSERT(MP3D_E_PARAM == ret);
    ret = mp3dec_load_buf(&mp3d, 0, size, &finfo, 0, 0);
    ASSERT(MP3D_E_PARAM == ret);
    ret = mp3dec_load_buf(&mp3d, buf, (size_t)-1, &finfo, 0, 0);
    ASSERT(MP3D_E_PARAM == ret);
    ret = mp3dec_load_buf(&mp3d, buf, size, 0, 0, 0);
    ASSERT(MP3D_E_PARAM == ret);

    memset(&finfo, 0xff, sizeof(finfo));
    ret = mp3dec_load_buf(&mp3d, buf, 0, &finfo, 0, 0);
    ASSERT(0 == ret && 0 == finfo.samples);

    ret = mp3dec_detect_cb(&io, 0, size);
    ASSERT(MP3D_E_PARAM == ret);
    ret = mp3dec_detect_cb(&io, buf, (size_t)-1);
    ASSERT(MP3D_E_PARAM == ret);

    ret = mp3dec_load_cb(0, &io, buf, size, &finfo, 0, 0);
    ASSERT(MP3D_E_PARAM == ret);
    ret = mp3dec_load_cb(&mp3d, &io, 0, size, &finfo, 0, 0);
    ASSERT(MP3D_E_PARAM == ret);
    ret = mp3dec_load_cb(&mp3d, &io, buf, (size_t)-1, &finfo, 0, 0);
    ASSERT(MP3D_E_PARAM == ret);
    ret = mp3dec_load_cb(&mp3d, &io, buf, size, 0, 0, 0);
    ASSERT(MP3D_E_PARAM == ret);
    ret = mp3dec_load_cb(&mp3d, &io, buf, 0, &finfo, 0, 0);
    ASSERT(MP3D_E_PARAM == ret);

    ret = mp3dec_iterate_buf(0, size, frames_iterate_cb, 0);
    ASSERT(MP3D_E_PARAM == ret);
    ret = mp3dec_iterate_buf(buf, (size_t)-1, frames_iterate_cb, 0);
    ASSERT(MP3D_E_PARAM == ret);
    ret = mp3dec_iterate_buf(buf, size, 0, 0);
    ASSERT(MP3D_E_PARAM == ret);
    ret = mp3dec_iterate_buf(buf, 0, frames_iterate_cb, 0);
    ASSERT(0 == ret);

    ret = mp3dec_iterate_cb(0, buf, size, frames_iterate_cb, 0);
    ASSERT(MP3D_E_PARAM == ret);
    ret = mp3dec_iterate_cb(&io, 0, size, frames_iterate_cb, 0);
    ASSERT(MP3D_E_PARAM == ret);
    ret = mp3dec_iterate_cb(&io, buf, (size_t)-1, frames_iterate_cb, 0);
    ASSERT(MP3D_E_PARAM == ret);
    ret = mp3dec_iterate_cb(&io, buf, size, 0, 0);
    ASSERT(MP3D_E_PARAM == ret);
    ret = mp3dec_iterate_cb(&io, buf, 0, frames_iterate_cb, 0);
    ASSERT(MP3D_E_PARAM == ret);

    memset(&dec, 0, sizeof(dec));
    ret = mp3dec_ex_seek(&dec, 10); /* seek with zero initialized decoder - no-op without fail */
    ASSERT(0 == ret);
    ret = mp3dec_ex_read(&dec, (mp3d_sample_t*)buf, 10); /* read with zero initialized decoder - reads zero samples */
    ASSERT(0 == ret);
    mp3dec_ex_close(&dec); /* close zero initialized decoder - should not crash */

    ret = mp3dec_ex_open_buf(0, buf, size, MP3D_SEEK_TO_SAMPLE);
    ASSERT(MP3D_E_PARAM == ret);
    ret = mp3dec_ex_open_buf(&dec, 0, size, MP3D_SEEK_TO_SAMPLE);
    ASSERT(MP3D_E_PARAM == ret);
    ret = mp3dec_ex_open_buf(&dec, buf, (size_t)-1, MP3D_SEEK_TO_SAMPLE);
    ASSERT(MP3D_E_PARAM == ret);
    ret = mp3dec_ex_open_buf(&dec, buf, size, MP3D_SEEK_TO_SAMPLE | (MP3D_FLAGS_MASK + 1));
    ASSERT(MP3D_E_PARAM == ret);
    ret = mp3dec_ex_open_buf(&dec, buf, 0, MP3D_SEEK_TO_SAMPLE);
    ASSERT(0 == ret);
    ret = mp3dec_ex_read(&dec, (mp3d_sample_t*)buf, 10);
    ASSERT(0 == ret);
    mp3dec_ex_close(&dec);

    {
        /* Regression: out-of-range sample seek must not corrupt to_skip and crash in mp3dec_ex_read(). */
        static const uint8_t seek_oob_buf[] = {
            0xff,0xfd,0x16,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
            0xa5,0xce,0xa7,0x8b,0xff,0xff,0x00,0x00,0x00,0x00,
            0x47,0x45,0x58,0x00,0xff,0xfd,0x18,0xd6,0x64,0x41,
            0xae,0xce,0xd6,0x97,0x8a,0x4e,0x18,0x8b,0x82,0xff,
            0xfd,0x18,0xd6,0x45,0x54,0x18,0x8b,0x82,0x47,0x45,
            0x58,0x00,0xff,0xfd,0x18,0xd6,0x64,0x41,0x50,0x45,
            0x54,0x41,0x01,0x18,0xd6,0x64,0x41,0x50,0x45,0x54,
            0x41,0x01,0x00,0x00,0x00,0x00,0x00,0x00,0x23,0xff,
            0xfd,0x18,0xd6,0x64,0x41,0x50,0x45,0x54,0x41,0x47,
            0x45,0x58,0x00,0xff,0xfd,0x18,0xd6
        };
        mp3d_sample_t pcm[MINIMP3_MAX_SAMPLES_PER_FRAME];
        size_t r, total = 0;
        ret = mp3dec_ex_open_buf(&dec, seek_oob_buf, sizeof(seek_oob_buf), MP3D_SEEK_TO_SAMPLE | MP3D_ALLOW_MONO_STEREO_TRANSITION);
        ASSERT(0 == ret);
        do
        {
            r = mp3dec_ex_read(&dec, pcm, MINIMP3_MAX_SAMPLES_PER_FRAME);
            total += r;
        } while (r);
        ASSERT(2304 == total);
        ret = mp3dec_ex_seek(&dec, (uint64_t)3888454656);
        ASSERT(0 == ret);
        r = mp3dec_ex_read(&dec, pcm, MINIMP3_MAX_SAMPLES_PER_FRAME);
        ASSERT(0 == r);
        mp3dec_ex_close(&dec);
    }

    ret = mp3dec_ex_open_cb(0, &io, MP3D_SEEK_TO_SAMPLE);
    ASSERT(MP3D_E_PARAM == ret);
    ret = mp3dec_ex_open_cb(&dec, 0, MP3D_SEEK_TO_SAMPLE);
    ASSERT(MP3D_E_PARAM == ret);
    ret = mp3dec_ex_open_cb(&dec, &io, MP3D_SEEK_TO_SAMPLE | (MP3D_FLAGS_MASK + 1));
    ASSERT(MP3D_E_PARAM == ret);

    ret = mp3dec_ex_seek(0, 0);
    ASSERT(MP3D_E_PARAM == ret);

    ret = mp3dec_ex_read(0, (mp3d_sample_t*)buf, 10);
    ASSERT(0 == ret); /* invalid param case, no decoder structure to report an error */
    ret = mp3dec_ex_read(&dec, 0, 10);
    ASSERT(0 == ret && MP3D_E_PARAM == dec.last_error); /* invalid param case */
    ret = mp3dec_ex_read_frame(0, (mp3d_sample_t**)buf, &frame_info, 10);
    ASSERT(0 == ret); /* invalid param case, no decoder structure to report an error */
    ret = mp3dec_ex_read_frame(&dec, 0, &frame_info, 10);
    ASSERT(0 == ret && MP3D_E_PARAM == dec.last_error); /* invalid param case */
    ret = mp3dec_ex_read_frame(&dec, (mp3d_sample_t**)buf, 0, 10);
    ASSERT(0 == ret && MP3D_E_PARAM == dec.last_error); /* invalid param case */
    free(buf);

    ret = mp3dec_load(0, input_file_name, &finfo, 0, 0);
    ASSERT(MP3D_E_PARAM == ret);
    ret = mp3dec_load(&mp3d, 0, &finfo, 0, 0);
    ASSERT(MP3D_E_PARAM == ret);
    ret = mp3dec_load(&mp3d, input_file_name, 0, 0, 0);
    ASSERT(MP3D_E_PARAM == ret);
    ret = mp3dec_load(&mp3d, "not_foud", &finfo, 0, 0);
    ASSERT(MP3D_E_IOERROR == ret);

    memset(&mp3d, 0xff, sizeof(mp3d));
    memset(&finfo, 0xff, sizeof(finfo));
    ret = mp3dec_load(&mp3d, input_file_name, &finfo, progress_cb, 0);
    ASSERT(MP3D_E_USER == ret && 2304 == finfo.samples && 44100 == finfo.hz && 2 == finfo.channels && 3 == finfo.layer);
    ASSERT(NULL != finfo.buffer);
    free(finfo.buffer);

    ret = mp3dec_iterate(0, frames_iterate_cb, 0);
    ASSERT(MP3D_E_PARAM == ret);
    ret = mp3dec_iterate(input_file_name, 0, 0);
    ASSERT(MP3D_E_PARAM == ret);
    ret = mp3dec_iterate("not_foud", frames_iterate_cb, 0);
    ASSERT(MP3D_E_IOERROR == ret);

    ret = mp3dec_ex_open(0, input_file_name, MP3D_SEEK_TO_SAMPLE);
    ASSERT(MP3D_E_PARAM == ret);
    ret = mp3dec_ex_open(&dec, 0, MP3D_SEEK_TO_SAMPLE);
    ASSERT(MP3D_E_PARAM == ret);
    ret = mp3dec_ex_open(&dec, input_file_name, MP3D_SEEK_TO_SAMPLE | (MP3D_FLAGS_MASK + 1));
    ASSERT(MP3D_E_PARAM == ret);
    ret = mp3dec_ex_open(&dec, "not_foud", MP3D_SEEK_TO_SAMPLE);
    ASSERT(MP3D_E_IOERROR == ret);

    file = fopen(input_file_name, "rb");
    io.read = read_cb;
    io.seek = seek_cb;
    io.read_data = io.seek_data = file;

    ret = mp3dec_ex_open_cb(&dec, &io, MP3D_SEEK_TO_SAMPLE);
    ASSERT(0 == ret);
    ASSERT(5 == io_num);
    ASSERT(725760 == dec.samples); /* num samples detected */
    fail_io_num = 5;
    readed = mp3dec_ex_read(&dec, &sample, 1);
    ASSERT(0 == readed);
    ASSERT(MP3D_E_IOERROR == dec.last_error);
    readed = mp3dec_ex_read(&dec, &sample, 1);
    ASSERT(0 == readed);
    ASSERT(MP3D_E_IOERROR == dec.last_error); /* stays in error state */
    ret = mp3dec_ex_seek(&dec, 0);
    ASSERT(0 == ret);
    ASSERT(0 == dec.last_error); /* error state reset */
    readed = mp3dec_ex_read(&dec, &sample, 1);
    ASSERT(1 == readed);
    mp3dec_ex_close(&dec);

    ret = mp3dec_ex_open_cb(&dec, &io, MP3D_SEEK_TO_SAMPLE | MP3D_DO_NOT_SCAN);
    ASSERT(0 == ret);
    ASSERT(0 == dec.samples); /* num samples do not detected because of MP3D_DO_NOT_SCAN */
    readed = mp3dec_ex_read(&dec, &sample, 1);
    ASSERT(1 == readed);
    mp3dec_ex_close(&dec);

    fclose((FILE*)io.read_data);
    self_test_scfsi();
    printf("passed\n");
    return 0;
}

#ifdef LIBFUZZER
int LLVMFuzzerTestOneInput(const uint8_t *Data, size_t Size)
{
    decode_file(Data, Size, 0, 0, 0, 0);
    return 0;
}
#else

#if defined(__arm__) || defined(__aarch64__) || defined(__PPC__)
int main2(int argc, char *argv[]);
int main2(int argc, char *argv[])
#else
int main(int argc, char *argv[])
#endif
{
    int i, ref_size, do_self_test = 0;
    char *ref_file_name;
    char *output_file_name;
    char *input_file_name;
    FILE *file_out = NULL;
    FILE *file_ref;
    unsigned char *buf_ref;
#ifndef MINIMP3_NO_WAV
    char *ext;
#endif
    for(i = 1; i < argc; i++)
    {
        if (argv[i][0] != '-')
            break;
        switch (argv[i][1])
        {
        case 'm': i++; if (i < argc) mode = atoi(argv[i]); break;
        case 's': i++; if (i < argc) position = atoi(argv[i]); break;
        case 'p': i++; if (i < argc) portion  = atoi(argv[i]); break;
        case 'e': i++; if (i < argc) fail_io_num = atoi(argv[i]); break;
#ifdef MINIMP3_TEST
        case 'f': i++; if (i < argc) fail_malloc_num = atoi(argv[i]); break;
#endif
        case 'b': seek_to_byte = 1; break;
        case 't': do_self_test = 1; break;
        default:
            printf("error: unrecognized option\n");
            return 1;
        }
    }
    ref_file_name    = (argc > (i + 1)) ? argv[i + 1] : NULL;
    output_file_name = (argc > (i + 2)) ? argv[i + 2] : NULL;
    if (output_file_name)
    {
        file_out = fopen(output_file_name, "wb");
#ifndef MINIMP3_NO_WAV
        ext = strrchr(output_file_name, '.');
        if (ext && !strcasecmp(ext + 1, "wav"))
            wave_out = 1;
#endif
    }
    file_ref = ref_file_name ? fopen(ref_file_name, "rb") : NULL;
    buf_ref = preload(file_ref, &ref_size);
    if (file_ref)
        fclose(file_ref);
#ifdef __AFL_HAVE_MANUAL_CONTROL
    __AFL_INIT();
    while (__AFL_LOOP(1000)) {
#endif
    input_file_name  = (argc > i) ? argv[i] : NULL;
    if (!input_file_name)
    {
        printf("error: no file names given\n");
        return 1;
    }
    if (do_self_test)
        return self_test(input_file_name);
    decode_file(input_file_name, buf_ref, ref_size, file_out);
#ifdef __AFL_HAVE_MANUAL_CONTROL
    }
#endif
    if (buf_ref)
        free(buf_ref);
    if (file_out)
        fclose(file_out);
    return 0;
}

#if defined(__arm__) || defined(__aarch64__) || defined(__PPC__)
static const char *g_files[] = {
    "vectors/ILL2_center2.bit",
    "vectors/ILL2_dual.bit",
    "vectors/ILL2_dynx22.bit",
    "vectors/ILL2_dynx31.bit",
    "vectors/ILL2_dynx32.bit",
    "vectors/ILL2_ext_switching.bit",
    "vectors/ILL2_layer1.bit",
    "vectors/ILL2_layer3.bit",
    "vectors/ILL2_mono.bit",
    "vectors/ILL2_multilingual.bit",
    "vectors/ILL2_overalloc1.bit",
    "vectors/ILL2_overalloc2.bit",
    "vectors/ILL2_prediction.bit",
    "vectors/ILL2_samples.bit",
    "vectors/ILL2_scf63.bit",
    "vectors/ILL2_tca21.bit",
    "vectors/ILL2_tca30.bit",
    "vectors/ILL2_tca30_PC.bit",
    "vectors/ILL2_tca31_mtx0.bit",
    "vectors/ILL2_tca31_mtx2.bit",
    "vectors/ILL2_tca31_PC.bit",
    "vectors/ILL2_tca32_PC.bit",
    "vectors/ILL2_wrongcrc.bit",
    "vectors/ILL4_ext_id1.bit",
    "vectors/ILL4_sync.bit",
    "vectors/ILL4_wrongcrc.bit",
    "vectors/ILL4_wrong_length1.bit",
    "vectors/ILL4_wrong_length2.bit",
    "vectors/l1-fl1.bit",
    "vectors/l1-fl2.bit",
    "vectors/l1-fl3.bit",
    "vectors/l1-fl4.bit",
    "vectors/l1-fl5.bit",
    "vectors/l1-fl6.bit",
    "vectors/l1-fl7.bit",
    "vectors/l1-fl8.bit",
    "vectors/l2-fl10.bit",
    "vectors/l2-fl11.bit",
    "vectors/l2-fl12.bit",
    "vectors/l2-fl13.bit",
    "vectors/l2-fl14.bit",
    "vectors/l2-fl15.bit",
    "vectors/l2-fl16.bit",
    "vectors/l2-nonstandard-fl1_fl2_ff.bit",
    "vectors/l2-nonstandard-free_format.bit",
    "vectors/l2-nonstandard-test32-size.bit",
    "vectors/l2-test32.bit",
    "vectors/l3-compl.bit",
    "vectors/l3-he_32khz.bit",
    "vectors/l3-he_44khz.bit",
    "vectors/l3-he_48khz.bit",
    "vectors/l3-hecommon.bit",
    "vectors/l3-he_free.bit",
    "vectors/l3-he_mode.bit",
    "vectors/l3-nonstandard-big-iscf.bit",
    "vectors/l3-nonstandard-compl-sideinfo-bigvalues.bit",
    "vectors/l3-nonstandard-compl-sideinfo-blocktype.bit",
    "vectors/l3-nonstandard-compl-sideinfo-size.bit",
    "vectors/l3-nonstandard-sideinfo-size.bit",
    "vectors/l3-nonstandard-vbrtag-oob-read.bit",
    "vectors/l3-si.bit",
    "vectors/l3-si_block.bit",
    "vectors/l3-si_huff.bit",
    "vectors/l3-sin1k0db.bit",
    "vectors/l3-test45.bit",
    "vectors/l3-test46.bit",
    "vectors/M2L3_bitrate_16_all.bit",
    "vectors/M2L3_bitrate_22_all.bit",
    "vectors/M2L3_bitrate_24_all.bit",
    "vectors/M2L3_compl24.bit",
    "vectors/M2L3_noise.bit"
};
int main()
{
    size_t i;
    char buf[256];
    char *v[3];
    v[2] = buf;
    for (i = 0; i < sizeof(g_files)/sizeof(g_files[0]); i++)
    {
        int ret;
        const char *file = g_files[i];
        size_t len = strlen(file);
        strcpy(buf, file);
        buf[len - 3] = 'p';
        buf[len - 2] = 'c';
        buf[len - 1] = 'm';
        v[1] = (char*)file;
        printf("%s\n", file);
        ret = main2(3, v);
        if (ret)
            return ret;
    }
    return 0;
}
#endif
#endif
