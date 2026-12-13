#include "mikupan/mikupan_region.h"
#include "common.h"
#include "typedefs.h"
#include "enums.h"
#include "compress.h"

#include "graphics/graph3d/sglib.h"

#if defined(MIKUPAN_USE_GXM_BACKEND) && defined(__GNUC__)
#define MIKUPAN_PHOTO_FAST_DCT
#include <array>
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#define MIKUPAN_PHOTO_NEON
#include <arm_neon.h>
#endif
#endif

// most of the code in this file has been taken from the following sources:
// https://github.com/mattseabrook/LZSS/blob/main/1989/LZSS.C
// https://www-igm.univ-mlv.fr/~mac/ENS/DOC/COMP/BITIO.C
// https://www-igm.univ-mlv.fr/~mac/ENS/DOC/COMP/DCT.C

#define COLS      384
#define THRESHOLD	2   // encode string into position and length

#define PI 3.1415927f

// This macro is used to ensure correct rounding of integer values.
#define ROUND(a) (((a) < 0) ? (int)((a) - 0.5f) : (int)((a) + 0.5f))


MIKUPAN_NAMESPACE_BEGIN

typedef struct {
    char *file;
    u_char mask;
    int rack;
} BIT_FILE;

// Encoder state is separate from the decoder. ExpandFile can take several
// game ticks and keeps its input, quantizer and strip between calls.
struct PhotoBitWriter
{
    char *data;
    u_int capacity;
    u_int offset;
    int zeroes;
#ifdef MIKUPAN_PHOTO_FAST_DCT
    int pending;
    u_int rack;
#else
    u_char mask;
    int rack;
#endif
};

DCT_ROOT ZigZag[N * N] = 
{
    {0, 0},
    {0, 1}, {1, 0},
    {2, 0}, {1, 1}, {0, 2},
    {0, 3}, {1, 2}, {2, 1}, {3, 0},
    {4, 0}, {3, 1}, {2, 2}, {1, 3}, {0, 4},
    {0, 5}, {1, 4}, {2, 3}, {3, 2}, {4, 1}, {5, 0},
    {6, 0}, {5, 1}, {4, 2}, {3, 3}, {2, 4}, {1, 5}, {0, 6},
    {0, 7}, {1, 6}, {2, 5}, {3, 4}, {4, 3}, {5, 2}, {6, 1}, {7, 0},
    {7, 1}, {6, 2}, {5, 3}, {4, 4}, {3, 5}, {2, 6}, {1, 7},
    {2, 7}, {3, 6}, {4, 5}, {5, 4}, {6, 3}, {7, 2},
    {7, 3}, {6, 4}, {5, 5}, {4, 6}, {3, 7},
    {4, 7}, {5, 6}, {6, 5}, {7, 4},
    {7, 5}, {6, 6}, {5, 7},
    {6, 7}, {7, 6},
    {7, 7}
};
PHOTO_EXPAND photo_expand = {0};
short int dad[BUF_SIZE + 1] = {0};
short int lson[BUF_SIZE + 1] = {0};
short int rson[BUF_SIZE + 1 + 256] = {0};
u_char text[BUF_SIZE + F - 1] = {0};
short int matchpos = 0;
short int matchlen = 0;
static u_char pixelstrip[N][COLS];
static float C[N][N];
static float Ct[N][N];
static int InputRunLength;
static int quantum[N][N];
static char repair_flg;

static void InitCompress(char quality, float C[N][N], float Ct[N][N], int quantum[N][N]);
static void ForwardDCT(u_char **input, int (*output)[N],
                       const float C[N][N], const float Ct[N][N]);
static void InverseDCT(int (*input)[N], u_char **output);
static void WriteDCTData(PhotoBitWriter *output_file, int (*output_data)[N],
                         const int quantum[N][N]);
static u_short *ReadPixelStrip(u_short *input, u_char (*strip)[COLS], u_char type);
static int InputCode(BIT_FILE *input_file);
static void ReadDCTData(BIT_FILE *input_file, int (*input_data)[N]);
static void OutputCode(PhotoBitWriter *output_file, int code);
static u_short *WritePixelStrip(u_short *output, u_char (*strip)[COLS], u_char type);
static void OutputBits(PhotoBitWriter *bit_file, u_int code, int count);
static int InputBits(BIT_FILE *bit_file, int bit_count);

#if defined(MIKUPAN_USE_GXM_BACKEND) && defined(__GNUC__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
#define MIKUPAN_PHOTO_WORD_KEYS
template <bool RecordMatch>
static void InsertPhotoKey(short int r);
#endif

float SlideEncode(u_char *base, u_char *addrs, int max_size, u_int keep_bytes)
{
    short int s;
    short int r;
    short int len;
    short int codeptr;
    short int i;
    short int lastmatchlen;
    u_char c;
    u_char code[17];
    u_char mask;
    u_int incount;
    u_int size;
    u_int *savep;
    int save_size;

    incount = 0;
    size = 0;
    savep = (u_int *)addrs;
    save_size = max_size;

    addrs += 16;
    
    init_tree();
    
    code[0] = 0;
    codeptr = mask = 1;
    s = 0;
    r = BUF_SIZE - F;
    
    for (i = s; i < r; i++)
    {
        text[i] = 0;
    }

    for (len = 0; len < F && max_size != 0; len++)
    {
        c = *base++;
        max_size--;
        text[r + len] = c;
    }

    if ((incount = len) == 0) return 0.0f;
    
    for (i = 1; i <= F; i++)
    {
        insert_node(r - i);
    }
    
    insert_node(r);
    
    do
    {
        if (matchlen > len)
        {
            matchlen = len;
        }
        
        if (matchlen <= THRESHOLD)
        {
            matchlen = 1;
            code[0] |= mask;
            code[codeptr++] = text[r];
        }
        else
        {
            code[codeptr++] = matchpos;
            code[codeptr++] = ((matchpos >> 4) & 0xf0) | (matchlen - (THRESHOLD + 1));
        }
        
        if ((mask <<= 1) == 0)
        {
            // The caller retries with the DCT codec once the payload exceeds
            // the album budget. A completed block can only grow the stream.
            if (size + (u_int)codeptr > keep_bytes)
                return 1.0f;

            for (i = 0; i < codeptr; i++)
            {
                *addrs++ = code[i];
                size++;
            }
            
            code[0] = 0;
            codeptr = mask = 1;
        }
        
        lastmatchlen = matchlen;
        
        for (i = 0; i < lastmatchlen && max_size != 0; i++)
        {
            c = *base++;
            max_size--;
            delete_node(s);
            text[s] = c;
            if (s < F - 1)
            {
                text[s + BUF_SIZE] = c;
            }

            s = (s + 1) & (BUF_SIZE - 1);
            r = (r + 1) & (BUF_SIZE - 1);

#ifdef MIKUPAN_PHOTO_WORD_KEYS
            // Intermediate positions still update the exact tree. Skip
            // match tracking only if another insertion follows and its
            // bucket will remain nonempty after deleting s. That next
            // insertion necessarily overwrites matchpos and matchlen.
            if (i + 1 < lastmatchlen)
            {
                const int next = rson[BUF_SIZE + 1 + text[(r + 1) & (BUF_SIZE - 1)]];
                if (next != BUF_SIZE && next != s)
                {
                    InsertPhotoKey<false>(r);
                    continue;
                }
            }
#endif
            insert_node(r);
        }

        incount += i;
        
        while (i++ < lastmatchlen)
        {   
            delete_node(s);
            s = (s + 1) & (BUF_SIZE - 1);
            r = (r + 1) & (BUF_SIZE - 1);
            if (--len)
            {
                insert_node(r);
            }
        }
    } while (len > 0);
    
    if (codeptr > 1)
    {
        if (size + (u_int)codeptr > keep_bytes)
            return 1.0f;
        for (i = 0; i < codeptr; i++)
        {
            *addrs++ = code[i];
            size++;
        }
    }
    
    if (incount && size/incount)
    {
        // debug code?
    }
    
    savep[0] = size;
    for (i = 0; i < 3; i++)
    {
        savep[i + 1] = 0;
    }

    return (float)size / save_size;
}

void SlideDecode(u_char *base, u_char *addrs)
{
    u_char textbuf[BUF_SIZE + F - 1];
    int i;
    int j;
    int k;
    int r;
    int c;
    u_short flags;
    u_int rest;
    
    rest = *(int *)base;
    base += 16;

    for (i = 0; i < BUF_SIZE - F; i++)
    {
        textbuf[i] = 0;
    }
    
    r = BUF_SIZE - F;
    flags = 0;
    
    while(1)
    {
        if (((flags >>= 1) & 0x100) == 0)
        {
            c = *base++;
            if (rest == 0)
            {
                break;
            }
            rest--;
            
            flags = c | 0xff00;
        }
        
        if (flags & 1)
        {
            c = *base++;
            if (rest == 0)
            {
                break;
            }
            rest--;       
            
            *addrs++ = c;
            
            textbuf[r++] = c;
            r &= (BUF_SIZE - 1);
        }
        else
        {
            i = *base++;
            if (rest == 0)
            {
                break;
            }
            rest--;
            
            j = *base++;
            if (rest == 0)
            {
                break;
            }
            rest--;
            
            i |= ((j & 0xf0) << 4);
            j = (j & 0x0f) + THRESHOLD;

            for (k = 0; k <= j; k++)
            {
                c = textbuf[(i + k) & (BUF_SIZE - 1)];
                *addrs++ = c;
                textbuf[r++] = c;
                r &= (BUF_SIZE - 1);
            }
        }
    }
}

void init_tree()
{
    short int i;
    
    for (i = BUF_SIZE + 1; i < BUF_SIZE + 1 + 256; i++)
    {
        rson[i] = BUF_SIZE;
    }
    
    for (i = 0; i < BUF_SIZE; i++)
    {
        dad[i] = BUF_SIZE;
    }
}

#ifdef MIKUPAN_PHOTO_WORD_KEYS
// The root already identifies byte zero. Compare the rest in big-endian
// order so clz(xor) gives the length and one compare gives the tree side.
// memcpy permits an unaligned key, even next to the end of the ring.
static inline uint32_t ReadKeyWord(const u_char *p)
{
    uint32_t word;
    __builtin_memcpy(&word, p, sizeof(word));
    return __builtin_bswap32(word);
}

template <bool RecordMatch>
static void InsertPhotoKey(short int r)
{
    static_assert(F == 18);
    const u_char *key = text + r;
    int parent = BUF_SIZE + 1 + key[0];
    short *edge = &rson[parent];
    rson[r] = lson[r] = BUF_SIZE;
    int best = 0;
    int position = matchpos;
    int p;

    for (;;)
    {
        p = *edge;
        if (p == BUF_SIZE)
        {
            *edge = r;
            dad[r] = parent;
            if constexpr (RecordMatch)
            {
                matchlen = best;
                matchpos = position;
            }
            return;
        }

        const u_char *value = text + p;
        uint32_t a, b;
        int offset;
#pragma GCC unroll 4
        for (offset = 1; offset <= F - 4; offset += 4)
        {
            a = ReadKeyWord(key + offset);
            b = ReadKeyWord(value + offset);
            if (a != b)
                break;
        }
        if (offset == F - 1)
        {
            a = (uint32_t)key[offset] << 24;
            b = (uint32_t)value[offset] << 24;
            if (a == b)
                break;
        }

        // Ties keep the first match along the original tree path.
        int common = offset + (__builtin_clz(a ^ b) >> 3);
        if (RecordMatch && common > best)
        {
            best = common;
            position = p;
        }
        parent = p;
        edge = (a > b ? rson : lson) + p;
    }

    if constexpr (RecordMatch)
    {
        matchpos = p;
        matchlen = F;
    }
    dad[r] = dad[p];
    lson[r] = lson[p];
    rson[r] = rson[p];
    dad[lson[p]] = r;
    dad[rson[p]] = r;
    *edge = r;
    dad[p] = BUF_SIZE;
}

void insert_node(short int r)
{
    InsertPhotoKey<true>(r);
}
#else
void insert_node(short int r)
{
    short int p;
    short int cmp;
    short int i;
    u_char *key;

	cmp = 1;
    key = &text[r];
    p = BUF_SIZE + 1 + key[0];
	rson[r] = lson[r] = BUF_SIZE;
    matchlen = 0;
    
	while (1)
    {
        if (cmp >= 0)
        {
			if (rson[p] != BUF_SIZE)
            {
                p = rson[p];
            }
			else
            {
                rson[p] = r;
                dad[r] = p;
                return;
            }
		}
        else
        {
			if (lson[p] != BUF_SIZE)
            {
                p = lson[p];
            }
			else
            {
                lson[p] = r;
                dad[r] = p;
                return;
            }
		}
        
		for (i = 1; i < F; i++)
        {
			if ((cmp = key[i] - text[p + i]) != 0)
            {
                break;
            }
        }
        
		if (i > matchlen)
        {
			matchpos = p;
            matchlen = i;
			if (matchlen >= F)
            {
                break;
            }
		}
	}
    
	dad[r] = dad[p];
    lson[r] = lson[p];
    rson[r] = rson[p];
	dad[lson[p]] = r;
    dad[rson[p]] = r;
    
	if (rson[dad[p]] == p)
    {
        rson[dad[p]] = r;
    }
	else
    {
        lson[dad[p]] = r;
    }
    
	dad[p] = BUF_SIZE;
}
#endif

void delete_node(short int p)
{
    short int q;
    
    if (dad[p] == BUF_SIZE)
    {
        return;  /* not in tree */
    }
    
	if (rson[p] == BUF_SIZE)
    {
        q = lson[p];
    }
	else if (lson[p] == BUF_SIZE)
    {
        q = rson[p];
    }
	else
    {
		q = lson[p];
        
		if (rson[q] != BUF_SIZE)
        {
			do
            {
                q = rson[q];
            } while (rson[q] != BUF_SIZE);
            
			rson[dad[q]] = lson[q];
            dad[lson[q]] = dad[q];
			lson[q] = lson[p];
            dad[lson[p]] = q;
		}
        
		rson[q] = rson[p];  dad[rson[p]] = q;
	}
    
	dad[q] = dad[p];
    
    if (rson[dad[p]] == p)
    {
        rson[dad[p]] = q;
    }
    else
    {
        lson[dad[p]] = q;
    }
	
    dad[p] = BUF_SIZE;
}

float CompressFile(u_short *input, char *output, u_int max_tmp, char quality)
{
    int row;
    int col;
    int i;
    int j;
    u_char *input_array[N];
    int output_array[N][N];
    PhotoBitWriter bit_file = {};
    u_char strip[N][COLS];
    float forward[N][N], transpose[N][N];
    int factors[N][N];
    u_int size;
    u_short *top;
    u_short *addr;

    ((int*)output)[2] = 0;
    ((int*)output)[1] = 1;
    ((int*)output)[3] = 0;
    ((int*)output)[7] = quality;


    bit_file.data = output;
    bit_file.capacity = max_tmp;
    bit_file.offset = N * sizeof(int);
    InitCompress(quality, forward, transpose, factors);
    
    top = &input[N];
    
    for (i = 0; i < 3; i++)
    {
        bit_file.zeroes = 0;
#ifdef MIKUPAN_PHOTO_FAST_DCT
        bit_file.pending = 0;
#else
        bit_file.mask = 0x80;
#endif
        bit_file.rack = 0;
        
        ((int *)output)[i + 4] = (int)bit_file.offset;

        addr = top;
        
        for (row = 0, addr = top; row < 128; row += N)
        {
            addr = ReadPixelStrip(addr, strip, i);

            for (col = 0; col < COLS; col += N)
            {                
                for (j = 0; j < N; j++)
                {
                    input_array[j] = &strip[j][col];
                }

                ForwardDCT(input_array, output_array, forward, transpose);
                WriteDCTData(&bit_file, output_array, factors);
            }
        }

        OutputCode(&bit_file, 1);

        // Original stream leaves the partial byte untouched and aligns the
        // next colour plane to an absolute 16-byte address.
        ++bit_file.offset;
        const uintptr_t next = (uintptr_t)output + bit_file.offset;
        bit_file.offset += (u_int)((0u - next) & 15u);
    }

    size = bit_file.offset;
    *(u_int *)output = size;
    
    return (float)size / max_tmp;
}


char CheckPhotoExpandEnd()
{
    return photo_expand.sta == 1;
}

void InitPhotoExpand()
{
    photo_expand.sta = 0;
    photo_expand.cnt = 0;
}

void ReqPhotoExpand()
{
    InitPhotoExpand();
}

void ExpandFile(char *input, u_short *output2)
{
    int row;
    int col;
    int i;
    int j;
    int input_array[N][N];
    u_char *(output_array[N]);
    u_int quality;
    static u_int *in_header;
    static u_int *out_header;
    static u_short *top;
    static BIT_FILE bit_file;
    static u_short *output;
    u_int end;
    
    if (photo_expand.sta == 1)
    {
        return;
    }

    if (photo_expand.cnt == 0)
    {
        ((u_int *)output2)[0] = ((u_int *)input)[0];
        ((u_int *)output2)[3] = 0;
        ((u_int *)output2)[2] = 0;
        ((u_int *)output2)[1] = 0;
        
        top = &output2[N];
        
        bit_file.file = (char *)&((u_int *)input)[N];
        bit_file.mask = 0x80;
        bit_file.rack = 0;
        
        quality = ((u_int *)input)[7];
        
        out_header = (u_int *)output2;
        output = output2;
        in_header = (u_int *)input;

        InitCompress(quality, C, Ct, quantum);
    }
    
    row = photo_expand.cnt;
    i = photo_expand.cnt >> 3;
    
    if (i < 3)
    {
        if ((row & 7) == 0)
        {
            output = top;
            
            bit_file.file = (char *)((int)in_header[i + 4] + (int64_t)input);
            bit_file.mask = 0x80;
            bit_file.rack = 0;
            
            InputRunLength = 0;
        }
        
        end = (row & 7) * 16 + 16;

        for (row = end - 16; row < end; row += N)
        {
            repair_flg = 0;
            
            if (row >= 120)
            {
                repair_flg = 1;
            }
            
            for (col = 0; col < COLS; col += N)
            {
                for (j = 0; j < N; j++)
                {
                    output_array[j] = pixelstrip[j] + col;
                }
                
                ReadDCTData(&bit_file, input_array);
                InverseDCT(input_array, output_array);
            }
            
            output = WritePixelStrip(output, pixelstrip, i);
        }
        
        photo_expand.cnt++;
    }
    
    if (photo_expand.cnt >= 24)
    {
        photo_expand.cnt = 0;
        photo_expand.sta = 1;
    }
}

static void InitCompress(char quality, float C[N][N], float Ct[N][N], int quantum[N][N])
{
    u_int i;
    u_int j;
    float val;


    for (i = 0 ; i < N ; i++)
    {
        for (j = 0 ; j < N ; j++)
        {
            quantum[i][j] = (j * 2 / 3 + i * 2 / 3) * quality + quality + 1;
        }
    }
    
    val = 1.0f / SgSqrtf(N);

    for (i = 0 ; i < N ; i++)
    {
        C[0][i] = val;
        Ct[i][0] = C[0][i];
    }
    
    val = SgSqrtf(2.0f / N);
    
    for (i = 1 ; i < N ; i++)
    {
        for (j = 0 ; j < N ; j++)
        {
            C[i][j] = val * SgCosf(PI * (2 * j + 1) * i / (2.0f * N));
            Ct[j][i] = C[i][j];
        }
    }
}

#ifdef MIKUPAN_PHOTO_NEON
// Vectorise over four output columns, never over the eight inputs.
// Accumulate in increasing k order, as in the scalar DCT. On Cortex-A9
// VMLA uses the same two rounding steps as multiply followed by add.
static inline void PhotoDCTAccumulate(float32x4_t x, const float rows[][N],
                                      float32x4_t &a, float32x4_t &b)
{
    a = vmlaq_lane_f32(a, vld1q_f32(rows[0]), vget_low_f32(x), 0);
    b = vmlaq_lane_f32(b, vld1q_f32(rows[0] + 4), vget_low_f32(x), 0);
    a = vmlaq_lane_f32(a, vld1q_f32(rows[1]), vget_low_f32(x), 1);
    b = vmlaq_lane_f32(b, vld1q_f32(rows[1] + 4), vget_low_f32(x), 1);
    a = vmlaq_lane_f32(a, vld1q_f32(rows[2]), vget_high_f32(x), 0);
    b = vmlaq_lane_f32(b, vld1q_f32(rows[2] + 4), vget_high_f32(x), 0);
    a = vmlaq_lane_f32(a, vld1q_f32(rows[3]), vget_high_f32(x), 1);
    b = vmlaq_lane_f32(b, vld1q_f32(rows[3] + 4), vget_high_f32(x), 1);
}

static inline int32x4_t RoundPhotoDCT(float32x4_t x)
{
    // Add +/-0.5 according to the sign of each lane, then truncate.
    const uint32x4_t sign = vandq_u32(vreinterpretq_u32_f32(x), vdupq_n_u32(0x80000000u));
    const uint32x4_t half = vreinterpretq_u32_f32(vdupq_n_f32(0.5f));
    return vcvtq_s32_f32(vaddq_f32(x, vreinterpretq_f32_u32(vorrq_u32(sign, half))));
}

static void ForwardDCT(u_char **input, int (*output)[N],
                       const float C[N][N], const float Ct[N][N])
{
    static_assert(N == 8);
    float temp[N][N];
    for (int i = 0; i < N; ++i)
    {
        const int16x8_t row = vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(vld1_u8(input[i]))),
                                         vdupq_n_s16(128));
        float32x4_t a = vdupq_n_f32(0.0f), b = a;
        PhotoDCTAccumulate(vcvtq_f32_s32(vmovl_s16(vget_low_s16(row))), Ct, a, b);
        PhotoDCTAccumulate(vcvtq_f32_s32(vmovl_s16(vget_high_s16(row))), Ct + 4, a, b);
        vst1q_f32(temp[i], a);
        vst1q_f32(temp[i] + 4, b);
    }
    for (int i = 0; i < N; ++i)
    {
        float32x4_t a = vdupq_n_f32(0.0f), b = a;
        PhotoDCTAccumulate(vld1q_f32(C[i]), temp, a, b);
        PhotoDCTAccumulate(vld1q_f32(C[i] + 4), temp + 4, a, b);
        vst1q_s32(output[i], RoundPhotoDCT(a));
        vst1q_s32(output[i] + 4, RoundPhotoDCT(b));
    }
}
#else
static void ForwardDCT(u_char **input, int (*output)[N],
                       const float C[N][N], const float Ct[N][N])
{
    float temp[N][N];
    float temp1;
    u_int i;
    u_int j;
    u_int k;

    // MatrixMultiply(temp, input, Ct);
    for (i = 0 ; i < N ; i++)
    {
        for (j = 0 ; j < N ; j++)
        {
            temp[i][j] = 0.0f;
            
            for (k = 0 ; k < N ; k++)
            {
                 temp[i][j] += (input[i][k] - 128) * Ct[k][j];
            }
        }
    }

    // MatrixMultiply(output, C, temp);
    for (i = 0 ; i < N ; i++)
    {
        for (j = 0 ; j < N ; j++)
        {
            temp1 = 0.0f;
            
            for (k = 0 ; k < N ; k++)
            {
                temp1 += C[i][k] * temp[k][j];
            }
            
            output[i][j] = ROUND(temp1);
        }
    }
}
#endif

static void InverseDCT(int (*input)[N], u_char **output)
{
    float temp[N][N];
    float temp1;
    u_int i;
    u_int j;
    u_int k;

    // MatrixMultiply(temp, input, C);
    for (i = 0 ; i < N ; i++)
    {
        for (j = 0 ; j < N ; j++)
        {
            temp[i][j] = 0.0f;
            
            for (k = 0 ; k < N ; k++)
            {
                temp[i][j] += input[i][k] * C[k][j];
            }
        }
    }

    // MatrixMultiply(output, Ct, temp);
    for (i = 0 ; i < N ; i++)
    {
        for (j = 0 ; j < N ; j++)
        {
            temp1 = 0.0f;
            
            for (k = 0 ; k < N ; k++)
            {
                temp1 += Ct[i][k] * temp[k][j];
            }
            
            temp1 += 128.0f;
            
            if (temp1 < 0)
            {
                output[i][j] = 0;
            }
            else if (temp1 > 255)
            {
                output[i][j] = 255;
            }
            else
            {
                output[i][j] = ROUND(temp1);
            }
        }
    }
}

#ifdef MIKUPAN_PHOTO_FAST_DCT
// For the four album qualities d is 2..37. The rounded DCT magnitude
// is at most 2048 (8x8, pixels <=128 and |C|<=0.5). Ties are exact
// binary halves and any nontie is >=1/(2*d) away, so ROUND(float(n)/d)
// agrees with signed integer rounding. The upward reciprocal is exact
// for this range because (2048 + 18) * 37 < 2^17.
static inline int QuantizePhotoDCT(int value, int d)
{
    static constexpr auto reciprocal = [] {
        std::array<unsigned, 38> table{};
        for (unsigned i = 1; i < table.size(); ++i)
            table[i] = ((1u << 17) + i - 1) / i;
        return table;
    }();
    if (d < 1 || d > 37)
        return ROUND((float)value / d);
    const unsigned magnitude = value < 0 ? -value : value;
    const int q = ((magnitude + d / 2) * reciprocal[d]) >> 17;
    return value < 0 ? -q : q;
}

static void WriteDCTData(PhotoBitWriter *out, int (*values)[N],
                         const int factors[N][N])
{
    for (const auto &at : ZigZag)
    {
        const int row = at.row, col = at.col;
        const int value = values[row][col];
        const int d = factors[row][col];
        if (2 * (value < 0 ? -value : value) < d)
            ++out->zeroes;
        else
            OutputCode(out, QuantizePhotoDCT(value, d));
    }
}
#else
static void WriteDCTData(PhotoBitWriter *output_file, int (*output_data)[N],
                         const int quantum[N][N])
{
    int i;
    int row;
    int col;
    float result;

    for (i = 0; i < (N * N); i++)
    {
        row = ZigZag[i].row;
        col = ZigZag[i].col;
        result = (float)output_data[row][col] / quantum[row][col];
        
        OutputCode(output_file, ROUND(result));
    }
}
#endif

#ifdef MIKUPAN_PHOTO_NEON
static u_short *ReadPixelStrip(u_short *input, u_char (*strip)[COLS], u_char type)
{
    static_assert(COLS % 8 == 0);
    const int16x8_t shift = vdupq_n_s16(5 * type - 10);
    for (int i = 0; i < N; ++i)
    {
        for (int j = 0; j < COLS; j += 8, input += 8)
        {
            const uint8x8_t x = vmovn_u16(vshlq_u16(vld1q_u16(input), shift));
            vst1_u8(strip[i] + j, vmax_u8(vand_u8(x, vdup_n_u8(31)), vdup_n_u8(1)));
        }
    }
    return input;
}
#else
static u_short *ReadPixelStrip(u_short *input, u_char (*strip)[COLS], u_char type)
{
    int row;
    int col;
    u_short c;

    for (row = 0 ; row < N ; row++)
    {
        for (col = 0 ; col < COLS ; col++)
        {
            c = *input;
            
            if (type == 0)
            {
                strip[row][col] = (c / 1024) & 0x1f;
            }
            else if (type == 1)
            {
                strip[row][col] = (c / 32) & 0x1f;
            }
            else if (type == 2)
            {
                strip[row][col] = c & 0x1f;
            }
            
            if (strip[row][col] == 0)
            {
                strip[row][col] = 1;
            }
            
            input++;
        }
    }

    return input;
}
#endif

static int InputCode(BIT_FILE *input_file)
{
    int bit_count;
    int result;

    if (InputRunLength > 0)
    {
        InputRunLength--;
        return 0;
    }
    
    bit_count = InputBits(input_file, 2);
    
    if (bit_count == 0)
    {
        InputRunLength = InputBits(input_file, 4);
        return 0;
    }
    
    if (bit_count == 1)
    {
        bit_count = InputBits(input_file, 1) + 1;
    }
    else
    {
        bit_count = InputBits(input_file, 2) + (bit_count << 2) - 5;
    }
    
    result = InputBits(input_file, bit_count);
    
    if (result & (1 << (bit_count - 1)))
    {
        return result;
    }
    
    return result - (1 << bit_count) + 1;
}

static void ReadDCTData(BIT_FILE *input_file, int (*input_data)[N])
{
    int i;
    int row;
    int col;

    for (i = 0 ; i < (N * N) ; i++)
    {
        row = ZigZag[i].row;
        col = ZigZag[i].col;
        input_data[row][col] = InputCode(input_file) * quantum[row][col];
    }
}

#ifdef MIKUPAN_PHOTO_FAST_DCT
static void OutputCode(PhotoBitWriter *out, int code)
{
    if (!code)
    {
        ++out->zeroes;
        return;
    }
    while (out->zeroes > 0)
    {
        const int run = out->zeroes > 16 ? 16 : out->zeroes;
        OutputBits(out, run - 1, 6);  // 00 plus the 4-bit zero run
        out->zeroes -= run;
    }
    const unsigned magnitude = code < 0 ? -code : code;
    const unsigned bits = 32 - __builtin_clz(magnitude);
    const unsigned header = bits < 3 ? bits + 1 : bits + 5;
    const unsigned value = code < 0 ? ((1u << bits) - 1) - magnitude : magnitude;
    OutputBits(out, ((header & 15u) << bits) | value, bits + (bits < 3 ? 3 : 4));
}
#else
static void OutputCode(PhotoBitWriter *output_file, int code)
{
    int &OutputRunLength = output_file->zeroes;
    int top_of_range;
    int abs_code;
    int bit_count;

    if (code == 0)
    {
        OutputRunLength++;
        return;
    }
    
    if (OutputRunLength != 0)
    {
        while ( OutputRunLength > 0 )
        {
            OutputBits(output_file, 0, 2);
            if (OutputRunLength <= 16)
            {
                OutputBits(output_file, OutputRunLength - 1, 4);
                OutputRunLength = 0;
            }
            else
            {
                OutputBits(output_file, 15, 4);
                OutputRunLength -= 16;
            }
        }
    }
    
    if (code < 0)
    {
        abs_code = -code;
    }
    else
    {
        abs_code = code;
    }
    
    top_of_range = 1;
    bit_count = 1;
    
    while (abs_code > top_of_range)
    {
        bit_count++;
        top_of_range = (top_of_range + 1) * 2 - 1;
    }
    
    if (bit_count < 3)
    {
        OutputBits(output_file, (bit_count + 1), 3);
    }
    else
    {
        OutputBits(output_file, (bit_count + 5), 4);
    }
    
    if (code > 0)
    {
        OutputBits(output_file, code, bit_count);
    }
    else
    {
        OutputBits(output_file, (code + top_of_range), bit_count);
    }
}
#endif

static u_short *WritePixelStrip(u_short *output, u_char (*strip)[COLS], u_char type)
{
    int row;
    int col;

    for (row = 0 ; row < N ; row++)
    {
        for (col = 0 ; col < COLS ; col++)
        {
            if (strip[row][col] > 0x1f)
            {
                strip[row][col] = 0x1f;
            }
            
            if (type == 0)
            {
                *output = 0x8000;
                *output |= strip[row][col] << 10;
            }
            else if (type == 1)
            {
                *output |= (strip[row][col] & 0x1f) << 5;
            }
            else if (type == 2)
            {
                *output |= strip[row][col] & 0x1f;
            }
           
            output++;
        }
    }

    return output;
}

#ifdef MIKUPAN_PHOTO_FAST_DCT
static void OutputBits(PhotoBitWriter *out, u_int code, int count)
{
    // Append MSB first. At most 7 pending bits plus one code (<= 15).
    // Only the low pending bits are live after a complete byte is emitted.
    out->rack = (out->rack << count) | code;
    out->pending += count;
    while (out->pending >= 8)
    {
        out->pending -= 8;
        // Discarded quality passes still count every byte.
        if (out->offset < out->capacity)
            out->data[out->offset] = (char)(out->rack >> out->pending);
        ++out->offset;
    }
}
#else
static void OutputBits(PhotoBitWriter *bit_file, u_int code, int count)
{
    u_int mask;

    mask = 1 << (count - 1);
    
    while (mask != 0)
    {
        if (mask & code)
        {
            bit_file->rack |= bit_file->mask;
        }
        
        bit_file->mask >>= 1;
        
        if ( bit_file->mask == 0 )
        {
            // Count all bytes, including those in a discarded quality pass.
            if (bit_file->offset < bit_file->capacity)
                bit_file->data[bit_file->offset] = (char)bit_file->rack;
            ++bit_file->offset;
            bit_file->rack = 0;
            bit_file->mask = 0x80;
        }
        
        mask >>= 1;
    }
}
#endif

static int InputBits(BIT_FILE *bit_file, int bit_count)
{
    u_int mask;
    int return_value;

    mask = 1 << (bit_count - 1);
    return_value = 0;
    
    while (mask != 0)
    {
    	if (bit_file->mask == 0x80)
        {
    	    bit_file->rack = *bit_file->file++;
    	}
        
    	if (bit_file->rack & bit_file->mask)
        {
            return_value |= mask;
        }
        
        mask >>= 1;
        bit_file->mask >>= 1;
        
        if (bit_file->mask == 0)
        {
            bit_file->mask = 0x80;
        }
    }
    
    return return_value;
}

MIKUPAN_NAMESPACE_END
