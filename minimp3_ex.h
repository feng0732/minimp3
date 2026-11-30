#ifndef MINIMP3_EXT_H
#define MINIMP3_EXT_H
/*
    https://github.com/lieff/minimp3
    To the extent possible under law, the author(s) have dedicated all copyright and related and neighboring rights to this software to the public domain worldwide.
    This software is distributed without any warranty.
    See <http://creativecommons.org/publicdomain/zero/1.0/>.
*/
#include <stddef.h>
#include "minimp3.h"

/* flags for mp3dec_ex_open_* functions */
#define MP3D_SEEK_TO_BYTE   0      /* mp3dec_ex_seek seeks to byte in stream */
#define MP3D_SEEK_TO_SAMPLE 1      /* mp3dec_ex_seek precisely seeks to sample using index (created during duration calculation scan or when mp3dec_ex_seek called) */
#define MP3D_DO_NOT_SCAN    2      /* do not scan whole stream for duration if vbrtag not found, mp3dec_ex_t::samples will be filled only if mp3dec_ex_t::vbr_tag_found == 1 */
#ifdef MINIMP3_ALLOW_MONO_STEREO_TRANSITION
#define MP3D_ALLOW_MONO_STEREO_TRANSITION  4
#define MP3D_FLAGS_MASK 7
#else
#define MP3D_FLAGS_MASK 3
#endif

/* compile-time config */
#define MINIMP3_PREDECODE_FRAMES 2 /* frames to pre-decode and skip after seek (to fill internal structures) */
/*#define MINIMP3_SEEK_IDX_LINEAR_SEARCH*/ /* define to use linear index search instead of binary search on seek */
#define MINIMP3_IO_SIZE (128*1024) /* io buffer size for streaming functions, must be greater than MINIMP3_BUF_SIZE */
#define MINIMP3_BUF_SIZE (16*1024) /* buffer which can hold minimum 10 consecutive mp3 frames (~16KB) worst case */
/*#define MINIMP3_SCAN_LIMIT (256*1024)*/ /* how many bytes will be scanned to search first valid mp3 frame, to prevent stall on large non-mp3 files */
#define MINIMP3_ENABLE_RING 0      /* WIP enable hardware magic ring buffer if available, to make less input buffer memmove(s) in callback IO mode */

#if defined(MINIMP3_MALLOC) && defined(MINIMP3_FREE) && defined(MINIMP3_REALLOC)
/* ok */
#elif !defined(MINIMP3_MALLOC) && !defined(MINIMP3_FREE) && !defined(MINIMP3_REALLOC)
/* ok */
#else
#error "Must define all or none of MINIMP3_MALLOC, MINIMP3_FREE, and MINIMP3_REALLOC."
#endif

#ifndef MINIMP3_MALLOC
#define MINIMP3_MALLOC(sz)           malloc(sz)
#define MINIMP3_REALLOC(p,newsz)     realloc(p,newsz)
#define MINIMP3_FREE(p)              free(p)
#endif

/* return error codes */
#define MP3D_E_PARAM   -1
#define MP3D_E_MEMORY  -2
#define MP3D_E_IOERROR -3
#define MP3D_E_USER    -4  /* can be used to stop processing from callbacks without indicating specific error */
#define MP3D_E_DECODE  -5  /* decode error which can't be safely skipped, such as sample rate, layer and channels change */

typedef struct
{
    mp3d_sample_t *buffer;
    size_t samples; /* channels included, byte size = samples*sizeof(mp3d_sample_t) */
    int channels, hz, layer, avg_bitrate_kbps;
} mp3dec_file_info_t;

typedef struct
{
    const uint8_t *buffer;
    size_t size;
} mp3dec_map_info_t;

typedef struct
{
    uint64_t sample;
    uint64_t offset;
} mp3dec_frame_t;

typedef struct
{
    mp3dec_frame_t *frames;
    size_t num_frames, capacity;
} mp3dec_index_t;

/* region types reported by the mp3dec_iterate_regions_* audit functions */
#define MP3D_REGION_UNKNOWN 0   /* unexplained bytes: padding, garbage or any data the parser can not account for */
#define MP3D_REGION_AUDIO   1   /* one MPEG audio frame, see audio_status and the nominal sample range */
#define MP3D_REGION_TAG     2   /* metadata tag (ID3v2/ID3v1/APEv2, see tag_type) */

/* tag types for MP3D_REGION_TAG regions */
#define MP3D_TAG_ID3V2      0   /* leading ID3v2 tag (including an optional footer) */
#define MP3D_TAG_ID3V1      1   /* trailing 128-byte ID3v1 tag starting with "TAG" */
#define MP3D_TAG_ID3V1_PLUS 2   /* trailing 227-byte TAG+ extension */
#define MP3D_TAG_APEV2      3   /* trailing APEv2 tag (including its footer) */

/* decode status of an MP3D_REGION_AUDIO region */
#define MP3D_AUDIO_DECODED     0 /* frame decoded, decoded_samples carries the produced samples */
#define MP3D_AUDIO_UNDECODABLE 1 /* frame header and length are valid, but no audio can be decoded (e.g. missing bit reservoir) */

/* region flag bits */
#define MP3D_REGION_FLAG_VBRTAG 1 /* first frame carries a Xing/Info VBR tag (it is still reported as an audio region) */

typedef struct
{
    int type;          /* MP3D_REGION_* */
    uint64_t offset;   /* first byte of the region, relative to the start of the input stream */
    uint64_t size;     /* region size in bytes; regions tile the whole scanned byte range without gaps or overlaps */
    /* fields below are only meaningful for MP3D_REGION_AUDIO */
    int audio_status;  /* MP3D_AUDIO_*: whether the frame actually produced decodable audio */
    int region_flags;  /* MP3D_REGION_FLAG_* bit combination, 0 for non-audio regions */
    uint64_t samples_nominal_start; /* first nominal sample (channels included) covered by this frame */
    uint64_t samples_nominal_end;   /* one past the last nominal sample (channels included) */
    uint64_t decoded_samples;       /* samples (channels included) actually produced by decoding, 0 when undecodable */
    mp3dec_frame_info_t frame_info; /* frame metadata as mp3dec_decode_frame() reports it */
    /* fields below are only meaningful for MP3D_REGION_TAG */
    int tag_type;      /* MP3D_TAG_* */
} mp3dec_region_info_t;

/* Called for every region in file order. Returning non-zero stops the scan early and that value is
   propagated to the caller; the already emitted regions then cover exactly [0, scanned_size). */
typedef int (*MP3D_REGION_CB)(void *user_data, const mp3dec_region_info_t *region);

/* Optional collector adapter around MP3D_REGION_CB: builds a heap array of regions.
   On early scan termination scanned_size holds the extent of the confirmed byte range, which may be
   smaller than the input size; on a full scan it equals the whole input size. The array must be
   released with mp3dec_region_list_free(). */
typedef struct
{
    mp3dec_region_info_t *regions;
    size_t num_regions, capacity;
    uint64_t scanned_size;
} mp3dec_region_list_t;

typedef size_t (*MP3D_READ_CB)(void *buf, size_t size, void *user_data);
typedef int (*MP3D_SEEK_CB)(uint64_t position, void *user_data);

typedef struct
{
    MP3D_READ_CB read;
    void *read_data;
    MP3D_SEEK_CB seek;
    void *seek_data;
} mp3dec_io_t;

typedef struct
{
    mp3dec_t mp3d;
    mp3dec_map_info_t file;
    mp3dec_io_t *io;
    mp3dec_index_t index;
    uint64_t offset, samples, detected_samples, cur_sample, start_offset, end_offset;
    mp3dec_frame_info_t info;
    mp3d_sample_t buffer[MINIMP3_MAX_SAMPLES_PER_FRAME];
    size_t input_consumed, input_filled;
    int is_file, flags, vbr_tag_found, indexes_built;
    int free_format_bytes;
    int buffer_samples, buffer_consumed, to_skip, start_delay;
    int last_error;
} mp3dec_ex_t;

typedef int (*MP3D_ITERATE_CB)(void *user_data, const uint8_t *frame, int frame_size, int free_format_bytes, size_t buf_size, uint64_t offset, mp3dec_frame_info_t *info);
typedef int (*MP3D_PROGRESS_CB)(void *user_data, size_t file_size, uint64_t offset, mp3dec_frame_info_t *info);

#ifdef __cplusplus
extern "C" {
#endif

/* detect mp3/mpa format */
int mp3dec_detect_buf(const uint8_t *buf, size_t buf_size);
int mp3dec_detect_cb(mp3dec_io_t *io, uint8_t *buf, size_t buf_size);
/* decode whole buffer block */
int mp3dec_load_buf(mp3dec_t *dec, const uint8_t *buf, size_t buf_size, mp3dec_file_info_t *info, MP3D_PROGRESS_CB progress_cb, void *user_data);
int mp3dec_load_cb(mp3dec_t *dec, mp3dec_io_t *io, uint8_t *buf, size_t buf_size, mp3dec_file_info_t *info, MP3D_PROGRESS_CB progress_cb, void *user_data);
/* iterate through frames */
int mp3dec_iterate_buf(const uint8_t *buf, size_t buf_size, MP3D_ITERATE_CB callback, void *user_data);
int mp3dec_iterate_cb(mp3dec_io_t *io, uint8_t *buf, size_t buf_size, MP3D_ITERATE_CB callback, void *user_data);
/* full media audit: ordered list of audio frames, tags and unexplained byte ranges covering the whole input */
int mp3dec_iterate_regions_buf(const uint8_t *buf, size_t buf_size, MP3D_REGION_CB callback, void *user_data);
int mp3dec_iterate_regions_cb(mp3dec_io_t *io, uint8_t *buf, size_t buf_size, MP3D_REGION_CB callback, void *user_data);
int mp3dec_region_list_init(mp3dec_region_list_t *list);
int mp3dec_region_list_cb(void *user_data, const mp3dec_region_info_t *region);
void mp3dec_region_list_free(mp3dec_region_list_t *list);
/* streaming decoder with seeking capability */
int mp3dec_ex_open_buf(mp3dec_ex_t *dec, const uint8_t *buf, size_t buf_size, int flags);
int mp3dec_ex_open_cb(mp3dec_ex_t *dec, mp3dec_io_t *io, int flags);
void mp3dec_ex_close(mp3dec_ex_t *dec);
int mp3dec_ex_seek(mp3dec_ex_t *dec, uint64_t position);
size_t mp3dec_ex_read_frame(mp3dec_ex_t *dec, mp3d_sample_t **buf, mp3dec_frame_info_t *frame_info, size_t max_samples);
size_t mp3dec_ex_read(mp3dec_ex_t *dec, mp3d_sample_t *buf, size_t samples);
#ifndef MINIMP3_NO_STDIO
/* stdio versions of file detect, load, iterate and stream */
int mp3dec_detect(const char *file_name);
int mp3dec_load(mp3dec_t *dec, const char *file_name, mp3dec_file_info_t *info, MP3D_PROGRESS_CB progress_cb, void *user_data);
int mp3dec_iterate(const char *file_name, MP3D_ITERATE_CB callback, void *user_data);
int mp3dec_ex_open(mp3dec_ex_t *dec, const char *file_name, int flags);
#ifdef _WIN32
int mp3dec_detect_w(const wchar_t *file_name);
int mp3dec_load_w(mp3dec_t *dec, const wchar_t *file_name, mp3dec_file_info_t *info, MP3D_PROGRESS_CB progress_cb, void *user_data);
int mp3dec_iterate_w(const wchar_t *file_name, MP3D_ITERATE_CB callback, void *user_data);
int mp3dec_ex_open_w(mp3dec_ex_t *dec, const wchar_t *file_name, int flags);
#endif
#endif

#ifdef __cplusplus
}
#endif
#endif /*MINIMP3_EXT_H*/

#if defined(MINIMP3_IMPLEMENTATION) && !defined(_MINIMP3_EX_IMPLEMENTATION_GUARD)
#define _MINIMP3_EX_IMPLEMENTATION_GUARD
#include <limits.h>
#include "minimp3.h"

static void mp3dec_skip_id3v1(const uint8_t *buf, size_t *pbuf_size)
{
    size_t buf_size = *pbuf_size;
#ifndef MINIMP3_NOSKIP_ID3V1
    if (buf_size >= 128 && !memcmp(buf + buf_size - 128, "TAG", 3))
    {
        buf_size -= 128;
        if (buf_size >= 227 && !memcmp(buf + buf_size - 227, "TAG+", 4))
            buf_size -= 227;
    }
#endif
#ifndef MINIMP3_NOSKIP_APEV2
    if (buf_size > 32 && !memcmp(buf + buf_size - 32, "APETAGEX", 8))
    {
        const uint8_t *tag;
        uint32_t tag_size;
        buf_size -= 32;
        tag = buf + buf_size + 8 + 4;
        tag_size = ((uint32_t)tag[3] << 24) | (tag[2] << 16) | (tag[1] << 8) | tag[0];
        if (buf_size >= tag_size)
            buf_size -= tag_size;
    }
#endif
    *pbuf_size = buf_size;
}

static size_t mp3dec_skip_id3v2(const uint8_t *buf, size_t buf_size)
{
#define MINIMP3_ID3_DETECT_SIZE 10
#ifndef MINIMP3_NOSKIP_ID3V2
    if (buf_size >= MINIMP3_ID3_DETECT_SIZE && !memcmp(buf, "ID3", 3) && !((buf[5] & 15) || (buf[6] & 0x80) || (buf[7] & 0x80) || (buf[8] & 0x80) || (buf[9] & 0x80)))
    {
        size_t id3v2size = (((buf[6] & 0x7f) << 21) | ((buf[7] & 0x7f) << 14) | ((buf[8] & 0x7f) << 7) | (buf[9] & 0x7f)) + 10;
        if ((buf[5] & 16))
            id3v2size += 10; /* footer */
        return id3v2size;
    }
#endif
    return 0;
}

static void mp3dec_skip_id3(const uint8_t **pbuf, size_t *pbuf_size)
{
    uint8_t *buf = (uint8_t *)(*pbuf);
    size_t buf_size = *pbuf_size;
    size_t id3v2size = mp3dec_skip_id3v2(buf, buf_size);
    if (id3v2size)
    {
        if (id3v2size >= buf_size)
            id3v2size = buf_size;
        buf      += id3v2size;
        buf_size -= id3v2size;
    }
    mp3dec_skip_id3v1(buf, &buf_size);
    *pbuf = (const uint8_t *)buf;
    *pbuf_size = buf_size;
}

static int mp3dec_check_vbrtag(const uint8_t *frame, int frame_size, uint32_t *frames, int *delay, int *padding)
{
    static const char g_xing_tag[4] = { 'X', 'i', 'n', 'g' };
    static const char g_info_tag[4] = { 'I', 'n', 'f', 'o' };
#define FRAMES_FLAG     1
#define BYTES_FLAG      2
#define TOC_FLAG        4
#define VBR_SCALE_FLAG  8
    /* Side info offsets after header:
    /                Mono  Stereo
    /  MPEG1          17     32
    /  MPEG2 & 2.5     9     17*/
    bs_t bs[1];
    L3_gr_info_t gr_info[4];
    size_t frame_size_u;
    size_t tag_off;
    const uint8_t *tag;
    int flags;
    if (frame_size < (int)(HDR_SIZE + 8))
        return 0;
    bs_init(bs, frame + HDR_SIZE, frame_size - HDR_SIZE);
    if (HDR_IS_CRC(frame))
        get_bits(bs, 16);
    if (L3_read_side_info(bs, gr_info, frame) < 0)
        return 0; /* side info corrupted */

    frame_size_u = (size_t)frame_size;
    tag_off = HDR_SIZE + bs->pos/8;
    if (tag_off > frame_size_u || frame_size_u - tag_off < 8)
        return 0;
    tag = frame + tag_off;
    if (memcmp(g_xing_tag, tag, 4) && memcmp(g_info_tag, tag, 4))
        return 0;
    flags = tag[7];
    if (!((flags & FRAMES_FLAG)))
        return -1;
    tag_off += 8;
    if (frame_size_u - tag_off < 4)
        return 0;
    tag = frame + tag_off;
    *frames = ((uint32_t)tag[0] << 24) | (tag[1] << 16) | (tag[2] << 8) | tag[3];
    tag_off += 4;
    if (flags & BYTES_FLAG)
    {
        if (frame_size_u - tag_off < 4)
            return 0;
        tag_off += 4;
    }
    if (flags & TOC_FLAG)
    {
        if (frame_size_u - tag_off < 100)
            return 0;
        tag_off += 100;
    }
    if (flags & VBR_SCALE_FLAG)
    {
        if (frame_size_u - tag_off < 4)
            return 0;
        tag_off += 4;
    }
    *delay = *padding = 0;
    if (frame_size_u - tag_off < 1)
        return 0;
    tag = frame + tag_off;
    if (*tag)
    {   /* extension, LAME, Lavc, etc. Should be the same structure. */
        if (frame_size_u - tag_off <= 35)
            return 0;
        tag_off += 21;
        tag = frame + tag_off;
        *delay   = ((tag[0] << 4) | (tag[1] >> 4)) + (528 + 1);
        *padding = (((tag[1] & 0xF) << 8) | tag[2]) - (528 + 1);
    }
    return 1;
}

int mp3dec_detect_buf(const uint8_t *buf, size_t buf_size)
{
    return mp3dec_detect_cb(0, (uint8_t *)buf, buf_size);
}

int mp3dec_detect_cb(mp3dec_io_t *io, uint8_t *buf, size_t buf_size)
{
    int free_format_bytes = 0, frame_size;
    size_t filled;
    if (!buf || (size_t)-1 == buf_size || (io && buf_size < MINIMP3_BUF_SIZE))
        return MP3D_E_PARAM;
    filled = buf_size;
    if (io)
    {
        if (io->seek(0, io->seek_data))
            return MP3D_E_IOERROR;
        filled = io->read(buf, MINIMP3_ID3_DETECT_SIZE, io->read_data);
        if (filled > MINIMP3_ID3_DETECT_SIZE)
            return MP3D_E_IOERROR;
    }
    if (filled < MINIMP3_ID3_DETECT_SIZE)
        return MP3D_E_USER; /* too small, can't be mp3/mpa */
    if (mp3dec_skip_id3v2(buf, filled))
        return 0; /* id3v2 tag is enough evidence */
    if (io)
    {
        size_t readed = io->read(buf + MINIMP3_ID3_DETECT_SIZE, buf_size - MINIMP3_ID3_DETECT_SIZE, io->read_data);
        if (readed > (buf_size - MINIMP3_ID3_DETECT_SIZE))
            return MP3D_E_IOERROR;
        filled += readed;
        if (filled < MINIMP3_BUF_SIZE)
            mp3dec_skip_id3v1(buf, &filled);
    } else
    {
        mp3dec_skip_id3v1(buf, &filled);
        if (filled > MINIMP3_BUF_SIZE)
            filled = MINIMP3_BUF_SIZE;
    }
    mp3d_find_frame(buf, (int)filled, &free_format_bytes, &frame_size);
    if (frame_size)
        return 0; /* MAX_FRAME_SYNC_MATCHES consecutive frames found */
    return MP3D_E_USER;
}

int mp3dec_load_buf(mp3dec_t *dec, const uint8_t *buf, size_t buf_size, mp3dec_file_info_t *info, MP3D_PROGRESS_CB progress_cb, void *user_data)
{
    return mp3dec_load_cb(dec, 0, (uint8_t *)buf, buf_size, info, progress_cb, user_data);
}

int mp3dec_load_cb(mp3dec_t *dec, mp3dec_io_t *io, uint8_t *buf, size_t buf_size, mp3dec_file_info_t *info, MP3D_PROGRESS_CB progress_cb, void *user_data)
{
    uint64_t detected_samples = 0;
    size_t orig_buf_size = buf_size;
    int to_skip = 0;
    mp3dec_frame_info_t frame_info;
    size_t filled = 0, consumed = 0;
    int eof = 0, ret = 0;
    int samples;
    uint64_t samples_bytes;
    size_t allocated;
    size_t avg_bitrate_kbps = 0, frames = 0;

    if (!dec || !buf || !info || (size_t)-1 == buf_size || (io && buf_size < MINIMP3_BUF_SIZE))
        return MP3D_E_PARAM;
    memset(info, 0, sizeof(*info));
    memset(&frame_info, 0, sizeof(frame_info));

    /* skip id3 */
    if (io)
    {
        size_t id3v2size;
        if (io->seek(0, io->seek_data))
            return MP3D_E_IOERROR;
        filled = io->read(buf, MINIMP3_ID3_DETECT_SIZE, io->read_data);
        if (filled > MINIMP3_ID3_DETECT_SIZE)
            return MP3D_E_IOERROR;
        if (MINIMP3_ID3_DETECT_SIZE != filled)
            return 0;
        id3v2size = mp3dec_skip_id3v2(buf, filled);
        if (id3v2size)
        {
            if (io->seek(id3v2size, io->seek_data))
                return MP3D_E_IOERROR;
            filled = io->read(buf, buf_size, io->read_data);
            if (filled > buf_size)
                return MP3D_E_IOERROR;
        } else
        {
            size_t readed = io->read(buf + MINIMP3_ID3_DETECT_SIZE, buf_size - MINIMP3_ID3_DETECT_SIZE, io->read_data);
            if (readed > (buf_size - MINIMP3_ID3_DETECT_SIZE))
                return MP3D_E_IOERROR;
            filled += readed;
        }
        if (filled < MINIMP3_BUF_SIZE)
            mp3dec_skip_id3v1(buf, &filled);
    } else
    {
        mp3dec_skip_id3((const uint8_t **)&buf, &buf_size);
        if (!buf_size)
            return 0;
    }
    /* try to make allocation size assumption by first frame or vbr tag */
    mp3dec_init(dec);
    do
    {
        uint32_t frames;
        int i, delay, padding, ret, free_format_bytes = 0, frame_size = 0;
        const uint8_t *hdr;
        if (io)
        {
            if (!eof && filled - consumed < MINIMP3_BUF_SIZE)
            {   /* keep minimum 10 consecutive mp3 frames (~16KB) worst case */
                size_t readed;
                memmove(buf, buf + consumed, filled - consumed);
                filled -= consumed;
                consumed = 0;
                readed = io->read(buf + filled, buf_size - filled, io->read_data);
                if (readed > (buf_size - filled))
                    return MP3D_E_IOERROR;
                if (readed != (buf_size - filled))
                    eof = 1;
                filled += readed;
                if (eof)
                    mp3dec_skip_id3v1(buf, &filled);
            }
            i = mp3d_find_frame(buf + consumed, (int)(filled - consumed), &free_format_bytes, &frame_size);
            consumed += i;
            hdr = buf + consumed;
        } else
        {
            i = mp3d_find_frame(buf, (int)buf_size, &free_format_bytes, &frame_size);
            buf      += i;
            buf_size -= i;
            hdr = buf;
        }
        if (i && !frame_size)
            continue;
        if (!frame_size)
            return 0;
        frame_info.channels = HDR_IS_MONO(hdr) ? 1 : 2;
        frame_info.hz = hdr_sample_rate_hz(hdr);
        frame_info.layer = 4 - HDR_GET_LAYER(hdr);
        frame_info.bitrate_kbps = hdr_bitrate_kbps(hdr);
        frame_info.frame_bytes = frame_size;
        samples = hdr_frame_samples(hdr)*frame_info.channels;
        if (3 != frame_info.layer)
            break;
        ret = mp3dec_check_vbrtag(hdr, frame_size, &frames, &delay, &padding);
        if (ret > 0)
        {
            padding *= frame_info.channels;
            to_skip = delay*frame_info.channels;
            detected_samples = samples*(uint64_t)frames;
            if (detected_samples >= (uint64_t)to_skip)
                detected_samples -= to_skip;
            if (padding > 0 && detected_samples >= (uint64_t)padding)
                detected_samples -= padding;
            if (!detected_samples)
                return 0;
        }
        if (ret)
        {
            if (io)
            {
                consumed += frame_size;
            } else
            {
                buf      += frame_size;
                buf_size -= frame_size;
            }
        }
        break;
    } while(1);
    if (detected_samples)
        samples_bytes = detected_samples*sizeof(mp3d_sample_t);
    else
        samples_bytes = (uint64_t)(buf_size/frame_info.frame_bytes)*samples*sizeof(mp3d_sample_t);
    if (samples_bytes > (uint64_t)((size_t)-1) - MINIMP3_MAX_SAMPLES_PER_FRAME*sizeof(mp3d_sample_t))
        return MP3D_E_MEMORY; /* prevent size_t overflow from malicious VBR frame count (issue #140) */
    allocated = MINIMP3_MAX_SAMPLES_PER_FRAME*sizeof(mp3d_sample_t) + (size_t)samples_bytes;
    info->buffer = (mp3d_sample_t*)MINIMP3_MALLOC(allocated);
    if (!info->buffer)
        return MP3D_E_MEMORY;
    /* save info */
    info->channels = frame_info.channels;
    info->hz       = frame_info.hz;
    info->layer    = frame_info.layer;
    /* decode all frames */
    do
    {
        if ((allocated - info->samples*sizeof(mp3d_sample_t)) < MINIMP3_MAX_SAMPLES_PER_FRAME*sizeof(mp3d_sample_t))
        {
            mp3d_sample_t *alloc_buf;
            allocated *= 2;
            alloc_buf = (mp3d_sample_t*)MINIMP3_REALLOC(info->buffer, allocated);
            if (!alloc_buf)
                return MP3D_E_MEMORY;
            info->buffer = alloc_buf;
        }
        if (io)
        {
            if (!eof && filled - consumed < MINIMP3_BUF_SIZE)
            {   /* keep minimum 10 consecutive mp3 frames (~16KB) worst case */
                size_t readed;
                memmove(buf, buf + consumed, filled - consumed);
                filled -= consumed;
                consumed = 0;
                readed = io->read(buf + filled, buf_size - filled, io->read_data);
                if (readed != (buf_size - filled))
                    eof = 1;
                filled += readed;
                if (eof)
                    mp3dec_skip_id3v1(buf, &filled);
            }
            samples = mp3dec_decode_frame(dec, buf + consumed, (int)(filled - consumed), info->buffer + info->samples, &frame_info);
            consumed += frame_info.frame_bytes;
        } else
        {
            samples = mp3dec_decode_frame(dec, buf, (int)MINIMP3_MIN(buf_size, (size_t)INT_MAX), info->buffer + info->samples, &frame_info);
            buf      += frame_info.frame_bytes;
            buf_size -= frame_info.frame_bytes;
        }
        if (samples)
        {
            if (info->hz != frame_info.hz || info->layer != frame_info.layer)
            {
                ret = MP3D_E_DECODE;
                break;
            }
            if (info->channels && info->channels != frame_info.channels)
            {
#ifdef MINIMP3_ALLOW_MONO_STEREO_TRANSITION
                info->channels = 0; /* mark file with mono-stereo transition */
#else
                ret = MP3D_E_DECODE;
                break;
#endif
            }
            samples *= frame_info.channels;
            if (to_skip)
            {
                size_t skip = MINIMP3_MIN(samples, to_skip);
                to_skip -= skip;
                samples -= skip;
                memmove(info->buffer, info->buffer + skip, samples*sizeof(mp3d_sample_t));
            }
            info->samples += samples;
            avg_bitrate_kbps += frame_info.bitrate_kbps;
            frames++;
            if (progress_cb)
            {
                ret = progress_cb(user_data, orig_buf_size, orig_buf_size - buf_size, &frame_info);
                if (ret)
                    break;
            }
        }
    } while (frame_info.frame_bytes);
    if (detected_samples && info->samples > detected_samples)
        info->samples = detected_samples; /* cut padding */
    /* reallocate to normal buffer size */
    if (allocated != info->samples*sizeof(mp3d_sample_t))
    {
        mp3d_sample_t *alloc_buf = (mp3d_sample_t*)MINIMP3_REALLOC(info->buffer, info->samples*sizeof(mp3d_sample_t));
        if (!alloc_buf && info->samples)
            return MP3D_E_MEMORY;
        info->buffer = alloc_buf;
    }
    if (frames)
        info->avg_bitrate_kbps = (int)(avg_bitrate_kbps/frames);
    return ret;
}

int mp3dec_iterate_buf(const uint8_t *buf, size_t buf_size, MP3D_ITERATE_CB callback, void *user_data)
{
    const uint8_t *orig_buf = buf;
    mp3dec_frame_info_t frame_info;
    if (!buf || (size_t)-1 == buf_size || !callback)
        return MP3D_E_PARAM;
    /* skip id3 */
    mp3dec_skip_id3(&buf, &buf_size);
    if (!buf_size)
        return 0;
    memset(&frame_info, 0, sizeof(frame_info));
    do
    {
        int free_format_bytes = 0, frame_size = 0, ret;
        int i = mp3d_find_frame(buf, (int)buf_size, &free_format_bytes, &frame_size);
        const uint8_t *hdr;
        buf      += i;
        buf_size -= i;
        if (i && !frame_size)
            continue;
        if (!frame_size)
            break;
        hdr = buf;
        frame_info.channels = HDR_IS_MONO(hdr) ? 1 : 2;
        frame_info.hz = hdr_sample_rate_hz(hdr);
        frame_info.layer = 4 - HDR_GET_LAYER(hdr);
        frame_info.bitrate_kbps = hdr_bitrate_kbps(hdr);
        frame_info.frame_bytes = frame_size;

        if (callback)
        {
            if ((ret = callback(user_data, hdr, frame_size, free_format_bytes, buf_size, hdr - orig_buf, &frame_info)))
                return ret;
        }
        buf      += frame_size;
        buf_size -= frame_size;
    } while (1);
    return 0;
}

int mp3dec_iterate_cb(mp3dec_io_t *io, uint8_t *buf, size_t buf_size, MP3D_ITERATE_CB callback, void *user_data)
{
    size_t filled, consumed = 0;
    size_t id3v2size;
    uint64_t readed = 0;
    mp3dec_frame_info_t frame_info;
    int eof = 0;

    if (!io || !buf || (size_t)-1 == buf_size || buf_size < MINIMP3_BUF_SIZE || !callback)
        return MP3D_E_PARAM;
    filled = io->read(buf, MINIMP3_ID3_DETECT_SIZE, io->read_data), consumed = 0;
    memset(&frame_info, 0, sizeof(frame_info));
    if (filled > MINIMP3_ID3_DETECT_SIZE)
        return MP3D_E_IOERROR;
    if (MINIMP3_ID3_DETECT_SIZE != filled)
        return 0;
    id3v2size = mp3dec_skip_id3v2(buf, filled);
    if (id3v2size)
    {
        if (io->seek(id3v2size, io->seek_data))
            return MP3D_E_IOERROR;
        filled = io->read(buf, buf_size, io->read_data);
        if (filled > buf_size)
            return MP3D_E_IOERROR;
        readed += id3v2size;
    } else
    {
        size_t readed = io->read(buf + MINIMP3_ID3_DETECT_SIZE, buf_size - MINIMP3_ID3_DETECT_SIZE, io->read_data);
        if (readed > (buf_size - MINIMP3_ID3_DETECT_SIZE))
            return MP3D_E_IOERROR;
        filled += readed;
    }
    if (filled < MINIMP3_BUF_SIZE)
        mp3dec_skip_id3v1(buf, &filled);
    do
    {
        int free_format_bytes = 0, frame_size = 0, ret;
        int i = mp3d_find_frame(buf + consumed, (int)(filled - consumed), &free_format_bytes, &frame_size);
        const uint8_t *hdr;
        if (i && !frame_size)
        {
            consumed += i;
            continue;
        }
        if (!frame_size)
            break;
        hdr = buf + consumed + i;
        frame_info.channels = HDR_IS_MONO(hdr) ? 1 : 2;
        frame_info.hz = hdr_sample_rate_hz(hdr);
        frame_info.layer = 4 - HDR_GET_LAYER(hdr);
        frame_info.bitrate_kbps = hdr_bitrate_kbps(hdr);
        frame_info.frame_bytes = frame_size;

        readed += i;
        if (callback)
        {
            if ((ret = callback(user_data, hdr, frame_size, free_format_bytes, filled - consumed - i, readed, &frame_info)))
                return ret;
        }
        readed += frame_size;
        consumed += i + frame_size;
        if (!eof && filled - consumed < MINIMP3_BUF_SIZE)
        {   /* keep minimum 10 consecutive mp3 frames (~16KB) worst case */
            size_t readed;
            memmove(buf, buf + consumed, filled - consumed);
            filled -= consumed;
            consumed = 0;
            readed = io->read(buf + filled, buf_size - filled, io->read_data);
            if (readed > (buf_size - filled))
                return MP3D_E_IOERROR;
            if (readed != (buf_size - filled))
                eof = 1;
            filled += readed;
            if (eof)
                mp3dec_skip_id3v1(buf, &filled);
        }
    } while (1);
    return 0;
}

/* ===== full media audit: ordered audio/tag/unknown region list ===== */

typedef struct
{
    uint64_t offset, size;
    int tag_type;
} mp3dec_tail_tag_t;

typedef struct
{
    MP3D_REGION_CB callback;
    void *user_data;
    mp3dec_t dec;
    uint64_t pos;           /* absolute stream offset of the next byte to account for */
    uint64_t scanned_size;  /* all bytes up to this offset have been classified or queued as unknown */
    uint64_t sample_pos;    /* nominal sample cursor, channels included */
    uint64_t pending_start; /* start of the currently open unexplained-byte run */
    int have_pending;       /* whether an unexplained-byte run is open */
} mp3dec_region_scan_t;

static int mp3dec_region_flush_pending(mp3dec_region_scan_t *s)
{
    mp3dec_region_info_t region;
    int ret;
    if (!s->have_pending)
        return 0;
    memset(&region, 0, sizeof(region));
    region.type = MP3D_REGION_UNKNOWN;
    region.offset = s->pending_start;
    region.size = s->pos - s->pending_start;
    s->have_pending = 0;
    ret = s->callback(s->user_data, &region);
    if (ret)
        return ret;
    return 0;
}

static int mp3dec_region_emit_tag(mp3dec_region_scan_t *s, uint64_t offset, uint64_t size, int tag_type)
{
    mp3dec_region_info_t region;
    int ret = mp3dec_region_flush_pending(s);
    if (ret)
        return ret;
    memset(&region, 0, sizeof(region));
    region.type = MP3D_REGION_TAG;
    region.offset = offset;
    region.size = size;
    region.tag_type = tag_type;
    s->pos = offset + size;
    s->scanned_size = s->pos;
    return s->callback(s->user_data, &region);
}

static int mp3dec_region_emit_audio(mp3dec_region_scan_t *s, const uint8_t *hdr, int frame_size, int avail_bytes)
{
    mp3dec_region_info_t region;
    mp3d_sample_t pcm[MINIMP3_MAX_SAMPLES_PER_FRAME];
    uint32_t vbr_frames;
    int delay, padding, samples, nominal, vbr_tag, ret;
    ret = mp3dec_region_flush_pending(s);
    if (ret)
        return ret;
    memset(&region, 0, sizeof(region));
    region.type = MP3D_REGION_AUDIO;
    region.offset = s->pos;
    region.size = (uint64_t)frame_size;
    samples = mp3dec_decode_frame(&s->dec, hdr, avail_bytes, pcm, &region.frame_info);
    if (samples > 0)
    {
        region.audio_status = MP3D_AUDIO_DECODED;
        region.decoded_samples = (uint64_t)samples*(uint64_t)region.frame_info.channels;
    } else
    {
        region.audio_status = MP3D_AUDIO_UNDECODABLE;
        region.decoded_samples = 0;
    }
    /* every frame owns its nominal sample slot, so the nominal timeline stays contiguous */
    nominal = hdr_frame_samples(hdr)*region.frame_info.channels;
    region.samples_nominal_start = s->sample_pos;
    region.samples_nominal_end = s->sample_pos + (uint64_t)nominal;
    s->sample_pos += (uint64_t)nominal;
    vbr_tag = mp3dec_check_vbrtag(hdr, frame_size, &vbr_frames, &delay, &padding);
    if (vbr_tag)
        region.region_flags |= MP3D_REGION_FLAG_VBRTAG;
    s->pos += (uint64_t)frame_size;
    s->scanned_size = s->pos;
    return s->callback(s->user_data, &region);
}

/* Parses metadata tags at the end of a buffer, using the same signatures and guards as
   mp3dec_skip_id3v1(). Returns the number of bytes not covered by trailing tags; the
   discovered tags are returned in ascending file order. */
static size_t mp3dec_region_parse_tail(const uint8_t *buf, size_t buf_size, uint64_t base, mp3dec_tail_tag_t *tags, int *num_tags)
{
    size_t p = buf_size;
    int n = 0, i, j;
#ifndef MINIMP3_NOSKIP_ID3V1
    if (p >= 128 && !memcmp(buf + p - 128, "TAG", 3))
    {
        p -= 128;
        tags[n].offset = base + p; tags[n].size = 128; tags[n].tag_type = MP3D_TAG_ID3V1; n++;
        if (p >= 227 && !memcmp(buf + p - 227, "TAG+", 4))
        {
            p -= 227;
            tags[n].offset = base + p; tags[n].size = 227; tags[n].tag_type = MP3D_TAG_ID3V1_PLUS; n++;
        }
    }
#endif /* MINIMP3_NOSKIP_ID3V1 */
#ifndef MINIMP3_NOSKIP_APEV2
    if (p > 32 && !memcmp(buf + p - 32, "APETAGEX", 8))
    {
        const uint8_t *footer = buf + p - 32;
        uint32_t tag_size = ((uint32_t)footer[15] << 24) | ((uint32_t)footer[14] << 16) |
                            ((uint32_t)footer[13] << 8)  |  (uint32_t)footer[12];
        p -= 32;
        if (p >= (size_t)tag_size)
        {
            tags[n].offset = base + p - (size_t)tag_size; tags[n].size = (uint64_t)tag_size + 32; tags[n].tag_type = MP3D_TAG_APEV2; n++;
            p -= (size_t)tag_size;
        } else
        {
            p += 32; /* malformed APE footer: leave the bytes for the unexplained-byte region */
        }
    }
#endif /* MINIMP3_NOSKIP_APEV2 */
    /* tags are discovered back-to-front, reverse to ascending file order */
    for (i = 0, j = n - 1; i < j; i++, j--)
    {
        mp3dec_tail_tag_t tmp = tags[i];
        tags[i] = tags[j];
        tags[j] = tmp;
    }
    *num_tags = n;
    return p;
}

/* Shared scanner for memory (io == 0) and callback input. Chunked reads only move the buffer
   window; every emitted offset is absolute stream position, so both entry points produce
   identical region semantics. */
static int mp3dec_iterate_regions(mp3dec_io_t *io, uint8_t *buf, size_t buf_size, MP3D_REGION_CB callback, void *user_data)
{
    mp3dec_region_scan_t s;
    mp3dec_tail_tag_t tags[3];
    const uint8_t *p;
    uint64_t base = 0, data_end_abs = 0;
    size_t filled = 0, consumed = 0, span_end, id3v2size = 0, tail_bytes;
    int eof = 0, ret = 0, num_tags = 0, ti, free_format_bytes = 0;

    if (!buf || !callback || (size_t)-1 == buf_size || (io && buf_size < MINIMP3_BUF_SIZE))
        return MP3D_E_PARAM;

    memset(&s, 0, sizeof(s));
    memset(tags, 0, sizeof(tags));
    s.callback = callback;
    s.user_data = user_data;
    mp3dec_init(&s.dec);
    p = buf;

    if (io)
    {
        if (io->seek(0, io->seek_data))
            return MP3D_E_IOERROR;
        filled = io->read(buf, MINIMP3_ID3_DETECT_SIZE, io->read_data);
        if (filled > MINIMP3_ID3_DETECT_SIZE)
            return MP3D_E_IOERROR;
        if (filled < MINIMP3_ID3_DETECT_SIZE)
        {   /* whole stream fits in the first read and can not hold an ID3v2 tag */
            eof = 1;
            tail_bytes = mp3dec_region_parse_tail(buf, filled, 0, tags, &num_tags);
            data_end_abs = tail_bytes;
        } else
        {
            id3v2size = mp3dec_skip_id3v2(buf, filled);
            if (id3v2size)
            {
                if (io->seek(id3v2size, io->seek_data))
                    return MP3D_E_IOERROR;
                filled = io->read(buf, buf_size, io->read_data);
                if (filled > buf_size)
                    return MP3D_E_IOERROR;
                base = id3v2size;
                eof = (filled != buf_size);
                ret = mp3dec_region_emit_tag(&s, 0, id3v2size, MP3D_TAG_ID3V2);
                if (ret)
                    return ret;
                if (eof)
                {
                    tail_bytes = mp3dec_region_parse_tail(buf, filled, base, tags, &num_tags);
                    data_end_abs = base + tail_bytes;
                }
            } else
            {
                size_t readed = io->read(buf + MINIMP3_ID3_DETECT_SIZE, buf_size - MINIMP3_ID3_DETECT_SIZE, io->read_data);
                if (readed > (buf_size - MINIMP3_ID3_DETECT_SIZE))
                    return MP3D_E_IOERROR;
                filled += readed;
                eof = (readed != (buf_size - MINIMP3_ID3_DETECT_SIZE));
                if (eof)
                {
                    tail_bytes = mp3dec_region_parse_tail(buf, filled, 0, tags, &num_tags);
                    data_end_abs = tail_bytes;
                }
            }
        }
    } else
    {
        size_t orig_size = buf_size;
        eof = 1;
        id3v2size = mp3dec_skip_id3v2(buf, buf_size);
        if (id3v2size)
        {
            if (id3v2size >= buf_size)
                id3v2size = buf_size;
            ret = mp3dec_region_emit_tag(&s, 0, id3v2size, MP3D_TAG_ID3V2);
            if (ret)
                return ret;
            p += id3v2size;
            base = id3v2size;
            filled = orig_size - id3v2size;
        } else
        {
            filled = orig_size;
        }
        /* resolve trailing tags on the post-ID3v2 window so data_end_abs shares base's coordinate space */
        tail_bytes = mp3dec_region_parse_tail(p, filled, base, tags, &num_tags);
        data_end_abs = base + tail_bytes;
    }

    while (1)
    {
        int i, frame_size = 0, span;
        const uint8_t *hdr;
        if (io && (filled - consumed) < MINIMP3_BUF_SIZE)
        {   /* keep minimum 10 consecutive mp3 frames (~16KB) worst case; absolute offsets survive the memmove via base.
               Refills keep happening after EOF until the window holds the whole remaining tail. */
            size_t readed;
            memmove(buf, buf + consumed, filled - consumed);
            base += consumed;
            filled -= consumed;
            consumed = 0;
            if (!eof)
            {
                readed = io->read(buf + filled, buf_size - filled, io->read_data);
                if (readed > (buf_size - filled))
                    return MP3D_E_IOERROR;
                if (readed != (buf_size - filled))
                {
                    eof = 1;
                    tail_bytes = mp3dec_region_parse_tail(buf, filled + readed, base, tags, &num_tags);
                    data_end_abs = base + tail_bytes;
                }
                filled += readed;
            }
        }
        /* a malformed stream can make the trailing-tag span end before the current window start; clamp
           so data_end_abs - base (below) can not underflow and every remaining byte stays unexplained */
        if (eof && data_end_abs <= base)
            break;
        span_end = eof ? (size_t)(data_end_abs - base) : filled;
        if (consumed >= span_end)
            break;
        /* mp3d_find_frame() requires at least HDR_SIZE bytes: its i < mp3_bytes - HDR_SIZE loop
           condition underflows on a smaller (or empty) remaining span and would read past the buffer. */
        if (span_end - consumed < HDR_SIZE)
        {
            if (!s.have_pending)
            {
                s.have_pending = 1;
                s.pending_start = s.pos;
            }
            s.pos += span_end - consumed;
            s.scanned_size = s.pos;
            break;
        }
        /* Frame search stays inside the non-tag span: at EOF the trailing ID3v1/APEv2 bytes must not
           enter mp3d_find_frame()'s lookahead, otherwise the last audio frame fails its header match.
           free_format_bytes is per-search state, like in mp3dec_iterate_*(): a stale value from a
           previous frame would let a free-bitrate false sync borrow the old frame length. */
        free_format_bytes = 0;
        span = (int)MINIMP3_MIN(span_end - consumed, (size_t)INT_MAX);
        i = mp3d_find_frame(p + consumed, span, &free_format_bytes, &frame_size);
        if (i)
        {   /* bytes skipped while searching for sync stay unexplained */
            if (!s.have_pending)
            {
                s.have_pending = 1;
                s.pending_start = s.pos;
            }
            s.pos += (uint64_t)i;
            s.scanned_size = s.pos;
            consumed += (size_t)i;
            if (!frame_size)
                continue;
        }
        if (!frame_size)
            break;
        if ((uint64_t)consumed + (uint64_t)frame_size > span_end)
            break; /* candidate crosses into the trailing tag region; the remaining bytes are unexplained */
        hdr = p + consumed;
        ret = mp3dec_region_emit_audio(&s, hdr, frame_size, (int)MINIMP3_MIN(span_end - consumed, (size_t)INT_MAX));
        if (ret)
            return ret;
        consumed += (size_t)frame_size;
    }
    /* remaining bytes with no frame sync form the final unexplained run */
    ret = mp3dec_region_flush_pending(&s);
    if (ret)
        return ret;
    /* trailing tags close the partition, in ascending file order */
    for (ti = 0; ti < num_tags; ti++)
    {
        ret = mp3dec_region_emit_tag(&s, tags[ti].offset, tags[ti].size, tags[ti].tag_type);
        if (ret)
            return ret;
    }
    return 0;
}

int mp3dec_iterate_regions_buf(const uint8_t *buf, size_t buf_size, MP3D_REGION_CB callback, void *user_data)
{
    return mp3dec_iterate_regions(0, (uint8_t *)buf, buf_size, callback, user_data);
}

int mp3dec_iterate_regions_cb(mp3dec_io_t *io, uint8_t *buf, size_t buf_size, MP3D_REGION_CB callback, void *user_data)
{
    if (!io)
        return MP3D_E_PARAM;
    return mp3dec_iterate_regions(io, buf, buf_size, callback, user_data);
}

int mp3dec_region_list_init(mp3dec_region_list_t *list)
{
    if (!list)
        return MP3D_E_PARAM;
    memset(list, 0, sizeof(*list));
    return 0;
}

int mp3dec_region_list_cb(void *user_data, const mp3dec_region_info_t *region)
{
    mp3dec_region_list_t *list = (mp3dec_region_list_t *)user_data;
    mp3dec_region_info_t *alloc;
    size_t new_capacity;
    if (!list || !region)
        return MP3D_E_PARAM;
    if (list->num_regions + 1 > list->capacity)
    {
        new_capacity = list->capacity ? list->capacity*2 : 64;
        if (new_capacity < list->capacity || new_capacity > (size_t)-1 / sizeof(mp3dec_region_info_t))
            return MP3D_E_MEMORY;
        alloc = (mp3dec_region_info_t *)MINIMP3_REALLOC(list->regions, sizeof(mp3dec_region_info_t)*new_capacity);
        if (!alloc)
            return MP3D_E_MEMORY;
        list->regions = alloc;
        list->capacity = new_capacity;
    }
    list->regions[list->num_regions++] = *region;
    list->scanned_size = region->offset + region->size;
    return 0;
}

void mp3dec_region_list_free(mp3dec_region_list_t *list)
{
    if (!list)
        return;
    if (list->regions)
        MINIMP3_FREE(list->regions);
    memset(list, 0, sizeof(*list));
}

static int mp3dec_load_index(void *user_data, const uint8_t *frame, int frame_size, int free_format_bytes, size_t buf_size, uint64_t offset, mp3dec_frame_info_t *info)
{
    mp3dec_frame_t *idx_frame;
    mp3dec_ex_t *dec = (mp3dec_ex_t *)user_data;
    if (!dec->index.frames && !dec->start_offset)
    {   /* detect VBR tag and try to avoid full scan */
        uint32_t frames;
        int delay, padding;
        dec->info = *info;
        dec->start_offset = dec->offset = offset;
        dec->end_offset   = offset + buf_size;
        dec->free_format_bytes = free_format_bytes; /* should not change */
        if (3 == dec->info.layer)
        {
            int ret = mp3dec_check_vbrtag(frame, frame_size, &frames, &delay, &padding);
            if (ret)
                dec->start_offset = dec->offset = offset + frame_size;
            if (ret > 0)
            {
                padding *= info->channels;
                dec->start_delay = dec->to_skip = delay*info->channels;
                dec->samples = hdr_frame_samples(frame)*info->channels*(uint64_t)frames;
                if (dec->samples >= (uint64_t)dec->start_delay)
                    dec->samples -= dec->start_delay;
                if (padding > 0 && dec->samples >= (uint64_t)padding)
                    dec->samples -= padding;
                dec->detected_samples = dec->samples;
                dec->vbr_tag_found = 1;
                return MP3D_E_USER;
            } else if (ret < 0)
                return 0;
        }
    }
    if (dec->flags & MP3D_DO_NOT_SCAN)
        return MP3D_E_USER;
    if (dec->index.num_frames + 1 > dec->index.capacity)
    {
        mp3dec_frame_t *alloc_buf;
        if (!dec->index.capacity)
            dec->index.capacity = 4096;
        else
            dec->index.capacity *= 2;
        alloc_buf = (mp3dec_frame_t *)MINIMP3_REALLOC((void*)dec->index.frames, sizeof(mp3dec_frame_t)*dec->index.capacity);
        if (!alloc_buf)
            return MP3D_E_MEMORY;
        dec->index.frames = alloc_buf;
    }
    idx_frame = &dec->index.frames[dec->index.num_frames++];
    idx_frame->offset = offset;
    idx_frame->sample = dec->samples;
    if (!dec->buffer_samples && dec->index.num_frames < 256)
    {   /* for some cutted mp3 frames, bit-reservoir not filled and decoding can't be started from first frames */
        /* try to decode up to 255 first frames till samples starts to decode */
        dec->buffer_samples = mp3dec_decode_frame(&dec->mp3d, frame, (int)MINIMP3_MIN(buf_size, (size_t)INT_MAX), dec->buffer, info);
        dec->samples += dec->buffer_samples*info->channels;
    } else
        dec->samples += hdr_frame_samples(frame)*info->channels;
    return 0;
}

int mp3dec_ex_open_buf(mp3dec_ex_t *dec, const uint8_t *buf, size_t buf_size, int flags)
{
    int ret;
    if (!dec || !buf || (size_t)-1 == buf_size || (flags & (~MP3D_FLAGS_MASK)))
        return MP3D_E_PARAM;
    memset(dec, 0, sizeof(*dec));
    dec->file.buffer = buf;
    dec->file.size   = buf_size;
    dec->flags       = flags;
    mp3dec_init(&dec->mp3d);
    ret = mp3dec_iterate_buf(dec->file.buffer, dec->file.size, mp3dec_load_index, dec);
    if (ret && MP3D_E_USER != ret)
        return ret;
    mp3dec_init(&dec->mp3d);
    dec->buffer_samples = 0;
    dec->indexes_built = !(dec->vbr_tag_found || (flags & MP3D_DO_NOT_SCAN));
    dec->flags &= (~MP3D_DO_NOT_SCAN);
    return 0;
}

#ifndef MINIMP3_SEEK_IDX_LINEAR_SEARCH
static size_t mp3dec_idx_binary_search(mp3dec_index_t *idx, uint64_t position)
{
    size_t end = idx->num_frames, start = 0, index = 0;
    while (start <= end)
    {
        size_t mid = (start + end) / 2;
        if (idx->frames[mid].sample >= position)
        {   /* move left side. */
            if (idx->frames[mid].sample == position)
                return mid;
            end = mid - 1;
        }  else
        {   /* move to right side */
            index = mid;
            start = mid + 1;
            if (start == idx->num_frames)
                break;
        }
    }
    return index;
}
#endif

int mp3dec_ex_seek(mp3dec_ex_t *dec, uint64_t position)
{
    size_t i;
    if (!dec)
        return MP3D_E_PARAM;
    if (!(dec->flags & MP3D_SEEK_TO_SAMPLE))
    {
        if (dec->io)
        {
            dec->offset = position;
        } else
        {
            dec->offset = MINIMP3_MIN(position, dec->file.size);
        }
        dec->cur_sample = 0;
        goto do_exit;
    }
    if (dec->samples && position > dec->samples)
        position = dec->samples;
    dec->cur_sample = position;
    if (position > (UINT64_MAX - (uint64_t)dec->start_delay))
        position = UINT64_MAX;
    else
        position += dec->start_delay;
    if (0 == position)
    {   /* optimize seek to zero, no index needed */
seek_zero:
        dec->offset  = dec->start_offset;
        dec->to_skip = 0;
        goto do_exit;
    }
    if (!dec->indexes_built)
    {   /* no index created yet (vbr tag used to calculate track length or MP3D_DO_NOT_SCAN open flag used) */
        dec->indexes_built = 1;
        dec->samples = 0;
        dec->buffer_samples = 0;
        if (dec->io)
        {
            int ret;
            if (dec->io->seek(dec->start_offset, dec->io->seek_data))
                return MP3D_E_IOERROR;
            ret = mp3dec_iterate_cb(dec->io, (uint8_t *)dec->file.buffer, dec->file.size, mp3dec_load_index, dec);
            if (ret && MP3D_E_USER != ret)
                return ret;
        } else
        {
            int ret = mp3dec_iterate_buf(dec->file.buffer + dec->start_offset, dec->file.size - dec->start_offset, mp3dec_load_index, dec);
            if (ret && MP3D_E_USER != ret)
                return ret;
        }
        for (i = 0; i < dec->index.num_frames; i++)
            dec->index.frames[i].offset += dec->start_offset;
        dec->samples = dec->detected_samples;
    }
    if (!dec->index.frames)
        goto seek_zero; /* no frames in file - seek to zero */
#ifdef MINIMP3_SEEK_IDX_LINEAR_SEARCH
    for (i = 0; i < dec->index.num_frames; i++)
    {
        if (dec->index.frames[i].sample >= position)
            break;
    }
#else
    i = mp3dec_idx_binary_search(&dec->index, position);
#endif
    if (i)
    {
        int to_fill_bytes = 511;
        int skip_frames = MINIMP3_PREDECODE_FRAMES
#ifdef MINIMP3_SEEK_IDX_LINEAR_SEARCH
         + ((dec->index.frames[i].sample == position) ? 0 : 1)
#endif
        ;
        i -= MINIMP3_MIN(i, (size_t)skip_frames);
        if (3 == dec->info.layer)
        {
            while (i && to_fill_bytes)
            {   /* make sure bit-reservoir is filled when we start decoding */
                bs_t bs[1];
                L3_gr_info_t gr_info[4];
                int frame_bytes, frame_size;
                const uint8_t *hdr;
                if (dec->io)
                {
                    size_t readed;
                    hdr = dec->file.buffer;
                    if (dec->io->seek(dec->index.frames[i - 1].offset, dec->io->seek_data))
                        return MP3D_E_IOERROR;
                    readed = dec->io->read((uint8_t *)hdr, HDR_SIZE, dec->io->read_data);
                    if (readed != HDR_SIZE)
                        return MP3D_E_IOERROR;
                    frame_size = hdr_frame_bytes(hdr, dec->free_format_bytes) + hdr_padding(hdr);
                    readed = dec->io->read((uint8_t *)hdr + HDR_SIZE, frame_size - HDR_SIZE, dec->io->read_data);
                    if (readed != (size_t)(frame_size - HDR_SIZE))
                        return MP3D_E_IOERROR;
                    bs_init(bs, hdr + HDR_SIZE, frame_size - HDR_SIZE);
                } else
                {
                    hdr = dec->file.buffer + dec->index.frames[i - 1].offset;
                    frame_size = hdr_frame_bytes(hdr, dec->free_format_bytes) + hdr_padding(hdr);
                    bs_init(bs, hdr + HDR_SIZE, frame_size - HDR_SIZE);
                }
                if (HDR_IS_CRC(hdr))
                    get_bits(bs, 16);
                i--;
                if (L3_read_side_info(bs, gr_info, hdr) < 0)
                    break; /* frame not decodable, we can start from here */
                frame_bytes = (bs->limit - bs->pos)/8;
                to_fill_bytes -= MINIMP3_MIN(to_fill_bytes, frame_bytes);
            }
        }
    }
    dec->offset = dec->index.frames[i].offset;
    if (position > dec->index.frames[i].sample)
    {
        uint64_t to_skip64 = position - dec->index.frames[i].sample;
        dec->to_skip = (to_skip64 > (uint64_t)INT_MAX) ? INT_MAX : (int)to_skip64;
    } else
        dec->to_skip = 0;
    while ((i + 1) < dec->index.num_frames && !dec->index.frames[i].sample && !dec->index.frames[i + 1].sample)
    {   /* skip not decodable first frames */
        const uint8_t *hdr;
        int frame_samples;
        if (dec->io)
        {
            size_t readed;
            hdr = dec->file.buffer;
            if (dec->io->seek(dec->index.frames[i].offset, dec->io->seek_data))
                return MP3D_E_IOERROR;
            readed = dec->io->read((uint8_t *)hdr, HDR_SIZE, dec->io->read_data);
            if (readed != HDR_SIZE)
                return MP3D_E_IOERROR;
        } else
            hdr = dec->file.buffer + dec->index.frames[i].offset;
        frame_samples = hdr_frame_samples(hdr)*dec->info.channels;
        if (dec->to_skip > (INT_MAX - frame_samples))
            dec->to_skip = INT_MAX;
        else
            dec->to_skip += frame_samples;
        i++;
    }
do_exit:
    if (dec->io)
    {
        if (dec->io->seek(dec->offset, dec->io->seek_data))
            return MP3D_E_IOERROR;
    }
    dec->buffer_samples  = 0;
    dec->buffer_consumed = 0;
    dec->input_consumed  = 0;
    dec->input_filled    = 0;
    dec->last_error      = 0;
    mp3dec_init(&dec->mp3d);
    return 0;
}

size_t mp3dec_ex_read_frame(mp3dec_ex_t *dec, mp3d_sample_t **buf, mp3dec_frame_info_t *frame_info, size_t max_samples)
{
    uint64_t end_offset;
    size_t out_samples;
    int eof = 0;
    if (!dec || !buf || !frame_info)
    {
        if (dec)
            dec->last_error = MP3D_E_PARAM;
        return 0;
    }
    if (dec->detected_samples && dec->cur_sample >= dec->detected_samples)
        return 0; /* at end of stream */
    if (dec->last_error)
        return 0; /* error eof state, seek can reset it */
    *buf = NULL;
    end_offset = dec->end_offset ? dec->end_offset : dec->file.size;
    while (dec->buffer_consumed == dec->buffer_samples)
    {
        const uint8_t *dec_buf;
        if (dec->io)
        {
            if (!eof && (dec->input_filled - dec->input_consumed) < MINIMP3_BUF_SIZE)
            {   /* keep minimum 10 consecutive mp3 frames (~16KB) worst case */
                size_t readed;
                memmove((uint8_t*)dec->file.buffer, (uint8_t*)dec->file.buffer + dec->input_consumed, dec->input_filled - dec->input_consumed);
                dec->input_filled -= dec->input_consumed;
                dec->input_consumed = 0;
                readed = dec->io->read((uint8_t*)dec->file.buffer + dec->input_filled, dec->file.size - dec->input_filled, dec->io->read_data);
                if (readed > (dec->file.size - dec->input_filled))
                {
                    dec->last_error = MP3D_E_IOERROR;
                    readed = 0;
                }
                if (readed != (dec->file.size - dec->input_filled))
                    eof = 1;
                dec->input_filled += readed;
                if (eof)
                    mp3dec_skip_id3v1((uint8_t*)dec->file.buffer, &dec->input_filled);
            }
            dec_buf = dec->file.buffer + dec->input_consumed;
            if (!(dec->input_filled - dec->input_consumed))
                return 0;
            dec->buffer_samples = mp3dec_decode_frame(&dec->mp3d, dec_buf, (int)(dec->input_filled - dec->input_consumed), dec->buffer, frame_info);
            dec->input_consumed += frame_info->frame_bytes;
        } else
        {
            uint64_t buf_size;
            if (dec->offset >= end_offset)
                return 0;
            dec_buf = dec->file.buffer + dec->offset;
            buf_size = end_offset - dec->offset;
            if (!buf_size)
                return 0;
            dec->buffer_samples = mp3dec_decode_frame(&dec->mp3d, dec_buf, (int)MINIMP3_MIN(buf_size, (uint64_t)INT_MAX), dec->buffer, frame_info);
        }
        dec->buffer_consumed = 0;
        if (dec->info.hz != frame_info->hz || dec->info.layer != frame_info->layer)
        {
return_e_decode:
            dec->last_error = MP3D_E_DECODE;
            return 0;
        }
        if (dec->buffer_samples)
        {
            dec->buffer_samples *= frame_info->channels;
            if (dec->to_skip > 0)
            {
                size_t skip = MINIMP3_MIN(dec->buffer_samples, dec->to_skip);
                dec->buffer_consumed += skip;
                dec->to_skip -= skip;
            }
            if (
#ifdef MINIMP3_ALLOW_MONO_STEREO_TRANSITION
                !(dec->flags & MP3D_ALLOW_MONO_STEREO_TRANSITION) &&
#endif
                dec->buffer_consumed != dec->buffer_samples && dec->info.channels != frame_info->channels)
            {
                goto return_e_decode;
            }
        } else if (dec->to_skip > 0)
        {   /* In mp3 decoding not always can start decode from any frame because of bit reservoir,
               count skip samples for such frames */
            int frame_samples = hdr_frame_samples(dec_buf)*frame_info->channels;
            dec->to_skip -= MINIMP3_MIN(frame_samples, dec->to_skip);
        }
        dec->offset += frame_info->frame_bytes;
    }
    out_samples = MINIMP3_MIN((size_t)(dec->buffer_samples - dec->buffer_consumed), max_samples);
    if (dec->detected_samples)
    {   /* count decoded samples to properly cut padding */
        if (dec->cur_sample + out_samples >= dec->detected_samples)
            out_samples = dec->detected_samples - dec->cur_sample;
    }
    dec->cur_sample += out_samples;
    *buf = dec->buffer + dec->buffer_consumed;
    dec->buffer_consumed += out_samples;
    return out_samples;
}

size_t mp3dec_ex_read(mp3dec_ex_t *dec, mp3d_sample_t *buf, size_t samples)
{
    mp3dec_frame_info_t frame_info;
    size_t samples_requested;
    if (!dec || !buf)
    {
        if (dec)
            dec->last_error = MP3D_E_PARAM;
        return 0;
    }
    memset(&frame_info, 0, sizeof(frame_info));
    samples_requested = samples;
    while (samples)
    {
        mp3d_sample_t *buf_frame = NULL;
        size_t read_samples = mp3dec_ex_read_frame(dec, &buf_frame, &frame_info, samples);
        if (!read_samples)
        {
            break;
        }
        memcpy(buf, buf_frame, read_samples * sizeof(mp3d_sample_t));
        buf += read_samples;
        samples -= read_samples;
    }
    return samples_requested - samples;
}

int mp3dec_ex_open_cb(mp3dec_ex_t *dec, mp3dec_io_t *io, int flags)
{
    int ret;
    if (!dec || !io || (flags & (~MP3D_FLAGS_MASK)))
        return MP3D_E_PARAM;
    memset(dec, 0, sizeof(*dec));
#ifdef MINIMP3_HAVE_RING
    if (ret = mp3dec_open_ring(&dec->file, MINIMP3_IO_SIZE))
        return ret;
#else
    dec->file.size = MINIMP3_IO_SIZE;
    dec->file.buffer = (const uint8_t*)MINIMP3_MALLOC(dec->file.size);
    if (!dec->file.buffer)
        return MP3D_E_MEMORY;
#endif
    dec->flags = flags;
    dec->io = io;
    mp3dec_init(&dec->mp3d);
    if (io->seek(0, io->seek_data))
        return MP3D_E_IOERROR;
    ret = mp3dec_iterate_cb(io, (uint8_t *)dec->file.buffer, dec->file.size, mp3dec_load_index, dec);
    if (ret && MP3D_E_USER != ret)
        return ret;
    if (dec->io->seek(dec->start_offset, dec->io->seek_data))
        return MP3D_E_IOERROR;
    mp3dec_init(&dec->mp3d);
    dec->buffer_samples = 0;
    dec->indexes_built = !(dec->vbr_tag_found || (flags & MP3D_DO_NOT_SCAN));
    dec->flags &= (~MP3D_DO_NOT_SCAN);
    return 0;
}


#ifndef MINIMP3_NO_STDIO

#if defined(__linux__) || defined(__FreeBSD__)
#include <errno.h>
#include <sys/mman.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <unistd.h>
#include <fcntl.h>
#if !defined(_GNU_SOURCE)
#include <sys/ipc.h>
#include <sys/shm.h>
#endif
#if !defined(MAP_POPULATE) && defined(__linux__)
#define MAP_POPULATE 0x08000
#elif !defined(MAP_POPULATE)
#define MAP_POPULATE 0
#endif

static void mp3dec_close_file(mp3dec_map_info_t *map_info)
{
    if (map_info->buffer && MAP_FAILED != map_info->buffer)
        munmap((void *)map_info->buffer, map_info->size);
    map_info->buffer = 0;
    map_info->size   = 0;
}

static int mp3dec_open_file(const char *file_name, mp3dec_map_info_t *map_info)
{
    struct stat st;
    int file;
    if (!file_name)
        return MP3D_E_PARAM;
    memset(map_info, 0, sizeof(*map_info));
retry_open:
    file = open(file_name, O_RDONLY);
    if (file < 0 && (errno == EAGAIN || errno == EINTR))
        goto retry_open;
    if (file < 0 || fstat(file, &st) < 0)
    {
        close(file);
        return MP3D_E_IOERROR;
    }

    map_info->size = st.st_size;
retry_mmap:
    map_info->buffer = (const uint8_t *)mmap(NULL, st.st_size, PROT_READ, MAP_PRIVATE | MAP_POPULATE, file, 0);
    if (MAP_FAILED == map_info->buffer && (errno == EAGAIN || errno == EINTR))
        goto retry_mmap;
    close(file);
    if (MAP_FAILED == map_info->buffer)
        return MP3D_E_IOERROR;
    return 0;
}

#if MINIMP3_ENABLE_RING && defined(__linux__) && defined(_GNU_SOURCE)
#define MINIMP3_HAVE_RING
static void mp3dec_close_ring(mp3dec_map_info_t *map_info)
{
#if defined(__linux__) && defined(_GNU_SOURCE)
    if (map_info->buffer && MAP_FAILED != map_info->buffer)
        munmap((void *)map_info->buffer, map_info->size*2);
#else
    if (map_info->buffer)
    {
        shmdt(map_info->buffer);
        shmdt(map_info->buffer + map_info->size);
    }
#endif
    map_info->buffer = 0;
    map_info->size   = 0;
}

static int mp3dec_open_ring(mp3dec_map_info_t *map_info, size_t size)
{
    int memfd, page_size;
#if defined(__linux__) && defined(_GNU_SOURCE)
    void *buffer;
    int res;
#endif
    memset(map_info, 0, sizeof(*map_info));

#ifdef _SC_PAGESIZE
    page_size = sysconf(_SC_PAGESIZE);
#else
    page_size = getpagesize();
#endif
    map_info->size = (size + page_size - 1)/page_size*page_size;

#if defined(__linux__) && defined(_GNU_SOURCE)
    memfd = memfd_create("mp3_ring", 0);
    if (memfd < 0)
        return MP3D_E_MEMORY;

retry_ftruncate:
    res = ftruncate(memfd, map_info->size);
    if (res && (errno == EAGAIN || errno == EINTR))
        goto retry_ftruncate;
    if (res)
        goto error;

retry_mmap:
    map_info->buffer = (const uint8_t *)mmap(NULL, map_info->size*2, PROT_NONE, MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
    if (MAP_FAILED == map_info->buffer && (errno == EAGAIN || errno == EINTR))
        goto retry_mmap;
    if (MAP_FAILED == map_info->buffer || !map_info->buffer)
        goto error;
retry_mmap2:
    buffer = mmap((void *)map_info->buffer, map_info->size, PROT_READ | PROT_WRITE, MAP_FIXED | MAP_SHARED, memfd, 0);
    if (MAP_FAILED == map_info->buffer && (errno == EAGAIN || errno == EINTR))
        goto retry_mmap2;
    if (MAP_FAILED == map_info->buffer || buffer != (void *)map_info->buffer)
        goto error;
retry_mmap3:
    buffer = mmap((void *)map_info->buffer + map_info->size, map_info->size, PROT_READ | PROT_WRITE, MAP_FIXED | MAP_SHARED, memfd, 0);
    if (MAP_FAILED == map_info->buffer && (errno == EAGAIN || errno == EINTR))
        goto retry_mmap3;
    if (MAP_FAILED == map_info->buffer || buffer != (void *)(map_info->buffer + map_info->size))
        goto error;

    close(memfd);
    return 0;
error:
    close(memfd);
    mp3dec_close_ring(map_info);
    return MP3D_E_MEMORY;
#else
    memfd = shmget(IPC_PRIVATE, map_info->size, IPC_CREAT | 0700);
    if (memfd < 0)
        return MP3D_E_MEMORY;
retry_mmap:
    map_info->buffer = (const uint8_t *)mmap(NULL, map_info->size*2, PROT_NONE, MAP_PRIVATE, -1, 0);
    if (MAP_FAILED == map_info->buffer && (errno == EAGAIN || errno == EINTR))
        goto retry_mmap;
    if (MAP_FAILED == map_info->buffer)
        goto error;
    if (map_info->buffer != shmat(memfd, map_info->buffer, 0))
        goto error;
    if ((map_info->buffer + map_info->size) != shmat(memfd, map_info->buffer + map_info->size, 0))
        goto error;
    if (shmctl(memfd, IPC_RMID, NULL) < 0)
        return MP3D_E_MEMORY;
    return 0;
error:
    shmctl(memfd, IPC_RMID, NULL);
    mp3dec_close_ring(map_info);
    return MP3D_E_MEMORY;
#endif
}
#endif /*MINIMP3_ENABLE_RING*/
#elif defined(_WIN32)
#include <windows.h>

/* UWP (WINAPI_FAMILY_APP) exposes only the *_FromApp family of file APIs: CreateFileW,
   GetFileSize, CreateFileMapping and MapViewOfFile are gated to WINAPI_PARTITION_DESKTOP
   in the SDK headers. Old SDKs without winapifamily.h are assumed to be desktop. */
#if defined(WINAPI_FAMILY_PARTITION)
#if WINAPI_FAMILY_PARTITION(WINAPI_PARTITION_DESKTOP)
#  define MP3DEC_WINAPI_DESKTOP 1
#else
#  define MP3DEC_WINAPI_DESKTOP 0
#endif
#else
#  define MP3DEC_WINAPI_DESKTOP 1
#endif
#if !MP3DEC_WINAPI_DESKTOP && (!defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0A00)
#error "UWP build requires _WIN32_WINNT >= 0x0A00 (Windows 10): GetFileSizeEx/CreateFile2/*_FromApp are not available before that"
#endif

static void mp3dec_close_file(mp3dec_map_info_t *map_info)
{
    if (map_info->buffer)
        UnmapViewOfFile(map_info->buffer);
    map_info->buffer = 0;
    map_info->size   = 0;
}

static int mp3dec_open_file_h(HANDLE file, mp3dec_map_info_t *map_info)
{
    HANDLE mapping = NULL;
    LARGE_INTEGER s;

    memset(map_info, 0, sizeof(*map_info));

    if (!GetFileSizeEx(file, &s)) /* returns BOOL and fills all 64 bits of s, unlike GetFileSize */
        goto error;
    map_info->size = s.QuadPart;

#if MP3DEC_WINAPI_DESKTOP
    mapping = CreateFileMapping(file, NULL, PAGE_READONLY, 0, 0, NULL);
    if (!mapping)
        goto error;
    map_info->buffer = (const uint8_t*)MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, s.QuadPart);
#else
    mapping = CreateFileMappingFromApp(file, NULL, PAGE_READONLY, 0, NULL);
    if (!mapping)
        goto error;
    map_info->buffer = (const uint8_t*)MapViewOfFileFromApp(mapping, FILE_MAP_READ, 0, s.QuadPart);
#endif
    CloseHandle(mapping);
    if (!map_info->buffer)
        goto error;

    CloseHandle(file);
    return 0;
error:
    mp3dec_close_file(map_info);
    CloseHandle(file);
    return MP3D_E_IOERROR;
}
#if MP3DEC_WINAPI_DESKTOP
#define MP3DEC_CREATE_FILE(path, omode, smode, cflags) CreateFileW(path, omode, smode, NULL, cflags, 0, NULL)
#else
#define MP3DEC_CREATE_FILE(path, omode, smode, cflags) CreateFile2(path, omode, smode, cflags, NULL)
#endif
static int mp3dec_open_file(const char *file_name, mp3dec_map_info_t *map_info)
{
    /* the char* API is UTF-8 on Windows; use mp3dec_open_file_w()/mp3dec_*_w() for UTF-16 */
    wchar_t *file_name_w;
    int cch;
    HANDLE file;
    if (!file_name)
        return MP3D_E_PARAM;
    /* -1 means NUL-terminated input; the returned count includes the terminator */
    cch = MultiByteToWideChar(CP_UTF8, 0, file_name, -1, NULL, 0);
    if (cch < 2)
        return MP3D_E_PARAM;
    file_name_w = (wchar_t*)MINIMP3_MALLOC(cch * sizeof(wchar_t));
    if (!file_name_w)
        return MP3D_E_MEMORY;
    if (MultiByteToWideChar(CP_UTF8, 0, file_name, -1, file_name_w, cch) != cch)
    {
        MINIMP3_FREE((void*)file_name_w);
        return MP3D_E_PARAM;
    }
    file = MP3DEC_CREATE_FILE(file_name_w, GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING);
    MINIMP3_FREE((void*)file_name_w);
    if (INVALID_HANDLE_VALUE == file)
        return MP3D_E_IOERROR;
    return mp3dec_open_file_h(file, map_info);
}

static int mp3dec_open_file_w(const wchar_t *file_name, mp3dec_map_info_t *map_info)
{
    HANDLE file;
    if (!file_name)
        return MP3D_E_PARAM;
    file = MP3DEC_CREATE_FILE(file_name, GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING);
    if (INVALID_HANDLE_VALUE == file)
        return MP3D_E_IOERROR;
    return mp3dec_open_file_h(file, map_info);
}
#undef MP3DEC_CREATE_FILE
#undef MP3DEC_WINAPI_DESKTOP
#else
#include <stdio.h>

static void mp3dec_close_file(mp3dec_map_info_t *map_info)
{
    if (map_info->buffer)
        MINIMP3_FREE((void *)map_info->buffer);
    map_info->buffer = 0;
    map_info->size = 0;
}

static int mp3dec_open_file(const char *file_name, mp3dec_map_info_t *map_info)
{
    FILE *file;
    long size = -1;
    int res;
    if (!file_name)
        return MP3D_E_PARAM;
    memset(map_info, 0, sizeof(*map_info));
    file = fopen(file_name, "rb");
    if (!file)
        return MP3D_E_IOERROR;
    res = MP3D_E_IOERROR;
    if (fseek(file, 0, SEEK_END))
        goto error;
    size = ftell(file);
    if (size < 0)
        goto error;
    map_info->size = (size_t)size;
    if (fseek(file, 0, SEEK_SET))
        goto error;
    map_info->buffer = (uint8_t *)MINIMP3_MALLOC(map_info->size);
    if (!map_info->buffer)
    {
        res = MP3D_E_MEMORY;
        goto error;
    }
    if (fread((void *)map_info->buffer, 1, map_info->size, file) != map_info->size)
        goto error;
    fclose(file);
    return 0;
error:
    mp3dec_close_file(map_info);
    fclose(file);
    return res;
}
#endif

static int mp3dec_detect_mapinfo(mp3dec_map_info_t *map_info)
{
    int ret = mp3dec_detect_buf(map_info->buffer, map_info->size);
    mp3dec_close_file(map_info);
    return ret;
}

static int mp3dec_load_mapinfo(mp3dec_t *dec, mp3dec_map_info_t *map_info, mp3dec_file_info_t *info, MP3D_PROGRESS_CB progress_cb, void *user_data)
{
    int ret = mp3dec_load_buf(dec, map_info->buffer, map_info->size, info, progress_cb, user_data);
    mp3dec_close_file(map_info);
    return ret;
}

static int mp3dec_iterate_mapinfo(mp3dec_map_info_t *map_info, MP3D_ITERATE_CB callback, void *user_data)
{
    int ret = mp3dec_iterate_buf(map_info->buffer, map_info->size, callback, user_data);
    mp3dec_close_file(map_info);
    return ret;
}

static int mp3dec_ex_open_mapinfo(mp3dec_ex_t *dec, int flags)
{
    int ret = mp3dec_ex_open_buf(dec, dec->file.buffer, dec->file.size, flags);
    dec->is_file = 1;
    if (ret)
        mp3dec_ex_close(dec);
    return ret;
}

int mp3dec_detect(const char *file_name)
{
    int ret;
    mp3dec_map_info_t map_info;
    if ((ret = mp3dec_open_file(file_name, &map_info)))
        return ret;
    return mp3dec_detect_mapinfo(&map_info);
}

int mp3dec_load(mp3dec_t *dec, const char *file_name, mp3dec_file_info_t *info, MP3D_PROGRESS_CB progress_cb, void *user_data)
{
    int ret;
    mp3dec_map_info_t map_info;
    if ((ret = mp3dec_open_file(file_name, &map_info)))
        return ret;
    return mp3dec_load_mapinfo(dec, &map_info, info, progress_cb, user_data);
}

int mp3dec_iterate(const char *file_name, MP3D_ITERATE_CB callback, void *user_data)
{
    int ret;
    mp3dec_map_info_t map_info;
    if ((ret = mp3dec_open_file(file_name, &map_info)))
        return ret;
    return mp3dec_iterate_mapinfo(&map_info, callback, user_data);
}

int mp3dec_ex_open(mp3dec_ex_t *dec, const char *file_name, int flags)
{
    int ret;
    if (!dec)
        return MP3D_E_PARAM;
    if ((ret = mp3dec_open_file(file_name, &dec->file)))
        return ret;
    return mp3dec_ex_open_mapinfo(dec, flags);
}

void mp3dec_ex_close(mp3dec_ex_t *dec)
{
#ifdef MINIMP3_HAVE_RING
    if (dec->io)
        mp3dec_close_ring(&dec->file);
#else
    if (dec->io && dec->file.buffer)
        MINIMP3_FREE((void*)dec->file.buffer);
#endif
    if (dec->is_file)
        mp3dec_close_file(&dec->file);
    if (dec->index.frames)
        MINIMP3_FREE(dec->index.frames);
    memset(dec, 0, sizeof(*dec));
}

#ifdef _WIN32
int mp3dec_detect_w(const wchar_t *file_name)
{
    int ret;
    mp3dec_map_info_t map_info;
    if ((ret = mp3dec_open_file_w(file_name, &map_info)))
        return ret;
    return mp3dec_detect_mapinfo(&map_info);
}

int mp3dec_load_w(mp3dec_t *dec, const wchar_t *file_name, mp3dec_file_info_t *info, MP3D_PROGRESS_CB progress_cb, void *user_data)
{
    int ret;
    mp3dec_map_info_t map_info;
    if ((ret = mp3dec_open_file_w(file_name, &map_info)))
        return ret;
    return mp3dec_load_mapinfo(dec, &map_info, info, progress_cb, user_data);
}

int mp3dec_iterate_w(const wchar_t *file_name, MP3D_ITERATE_CB callback, void *user_data)
{
    int ret;
    mp3dec_map_info_t map_info;
    if ((ret = mp3dec_open_file_w(file_name, &map_info)))
        return ret;
    return mp3dec_iterate_mapinfo(&map_info, callback, user_data);
}

int mp3dec_ex_open_w(mp3dec_ex_t *dec, const wchar_t *file_name, int flags)
{
    int ret;
    if ((ret = mp3dec_open_file_w(file_name, &dec->file)))
        return ret;
    return mp3dec_ex_open_mapinfo(dec, flags);
}
#endif
#else /* MINIMP3_NO_STDIO */
void mp3dec_ex_close(mp3dec_ex_t *dec)
{
#ifdef MINIMP3_HAVE_RING
    if (dec->io)
        mp3dec_close_ring(&dec->file);
#else
    if (dec->io && dec->file.buffer)
        MINIMP3_FREE((void*)dec->file.buffer);
#endif
    if (dec->index.frames)
        MINIMP3_FREE(dec->index.frames);
    memset(dec, 0, sizeof(*dec));
}
#endif

#endif /* MINIMP3_IMPLEMENTATION && !_MINIMP3_EX_IMPLEMENTATION_GUARD */
