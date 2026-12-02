/*
 * Saturn OS: picture loader (public domain).
 * BMP: uncompressed 8-bit (palette), 24-bit and 32-bit, bottom-up or
 * top-down. TGA: types 2 (uncompressed) and 10 (RLE), 16, 24 and 32 bits.
 * The whole file is read into cart RAM, then scaled (nearest pixel, keeping
 * the proportions) into a jo_color buffer of at most max_w x max_h.
 */
#include "pic.h"

#ifdef PIC_PC_TEST                                  /* PC test harness: it provides these two */
void *cmem_alloc(unsigned int bytes);
void cmem_free(void *p);
#else
#include "cmem.h"
#endif

/* while a picture loads: the file and an unpacked RLE TGA, in cart RAM
   (cmem), given back once the picture is scaled */
static unsigned char *file_buf, *tga_buf;
#define FILE_BUF    file_buf
#define TGA_BUF     tga_buf

static int release(int r)
{
    cmem_free(file_buf);
    cmem_free(tga_buf);
    file_buf = tga_buf = 0;
    return r;
}

static unsigned int rd16(const unsigned char *p) { return p[0] | (p[1] << 8); }
static unsigned int rd32(const unsigned char *p) { return rd16(p) | (rd16(p + 2) << 16); }

typedef struct
{
    const unsigned char *pix;       /* first byte of the stored rows */
    const unsigned char *pal;       /* BMP 8-bit: BGRx palette */
    int     w, h, bpp, stride;
    int     bottom_up;              /* row 0 stored last */
    int     tga;                    /* TGA pixel order (BGR(A), 16-bit ARGB1555) */
} src_img;

static jo_color pixel(const src_img *s, int x, int y)
{
    const unsigned char *p = s->pix + (s->bottom_up ? s->h - 1 - y : y) * s->stride;

    switch (s->bpp)
    {
    case 8:
        p = s->pal + 4 * p[x];
        return JO_COLOR_RGB(p[2], p[1], p[0]);
    case 16:                        /* TGA: little-endian A1R5G5B5 */
        {
            unsigned int v = rd16(p + 2 * x);

            return JO_COLOR_RGB(((v >> 10) & 31) << 3, ((v >> 5) & 31) << 3, (v & 31) << 3);
        }
    case 24:
        p += 3 * x;
        return JO_COLOR_RGB(p[2], p[1], p[0]);
    default:                        /* 32 */
        p += 4 * x;
        return JO_COLOR_RGB(p[2], p[1], p[0]);
    }
}

static int parse_bmp(const unsigned char *b, unsigned int size, src_img *s, char *info)
{
    unsigned int off = rd32(b + 10), hdr = rd32(b + 14), comp = rd32(b + 30);
    int h = (int)rd32(b + 22);

    s->w = (int)rd32(b + 18);
    s->h = h < 0 ? -h : h;
    s->bottom_up = h > 0;
    s->bpp = (int)rd16(b + 28);
    s->tga = 0;
    if (!(comp == 0 || (comp == 3 && s->bpp == 32)) || (s->bpp != 8 && s->bpp != 24 && s->bpp != 32))
        return -2;
    s->stride = ((s->w * s->bpp + 31) / 32) * 4;
    s->pix = b + off;
    s->pal = b + 14 + hdr;
    if (off + (unsigned int)(s->stride * s->h) > size)
        return -3;
    jo_sprintf(info, "%dX%d %d-BIT BMP", s->w, s->h, s->bpp);
    return 0;
}

static int parse_tga(const unsigned char *b, unsigned int size, src_img *s, char *info)
{
    int type = b[2], bytes;
    const unsigned char *p = b + 18 + b[0] + (b[1] ? rd16(b + 5) * ((b[7] + 7) / 8) : 0);

    s->w = (int)rd16(b + 12);
    s->h = (int)rd16(b + 14);
    s->bpp = b[16];
    s->bottom_up = !(b[17] & 0x20);
    s->tga = 1;
    s->pal = 0;
    if ((type != 2 && type != 10) || (s->bpp != 16 && s->bpp != 24 && s->bpp != 32))
        return -2;
    bytes = s->bpp / 8;
    s->stride = s->w * bytes;
    if (type == 2)
    {
        if ((unsigned int)(p - b) + (unsigned int)(s->stride * s->h) > size)
            return -3;
        s->pix = p;
    }
    else                            /* RLE: unpack */
    {
        unsigned int total = (unsigned int)(s->stride * s->h), o = 0;
        const unsigned char *end = b + size;

        tga_buf = (unsigned char *)cmem_alloc(total);
        if (!tga_buf)
            return -4;
        while (o < total && p < end)
        {
            int n = (*p & 0x7F) + 1, k;

            if (*p++ & 0x80)        /* a run of one pixel */
            {
                for (k = 0; k < n && o < total; k++, o += bytes)
                    jo_memcpy(TGA_BUF + o, p, bytes);
                p += bytes;
            }
            else
            {
                for (k = 0; k < n && o < total && p + bytes <= end; k++, o += bytes, p += bytes)
                    jo_memcpy(TGA_BUF + o, p, bytes);
            }
        }
        s->pix = TGA_BUF;
    }
    jo_sprintf(info, "%dX%d %d-BIT TGA%s", s->w, s->h, s->bpp, type == 10 ? " RLE" : "");
    return 0;
}

/* reads the file into cart RAM and finds its pixels */
static int load_src(const char *name, src_img *s, char *info)
{
    FIL f;
    UINT n = 0;
    unsigned int size;
    int r;

    if (f_open(&f, name, FA_READ) != FR_OK)
        return -1;
    size = (unsigned int)f_size(&f);
    file_buf = size >= 32 ? (unsigned char *)cmem_alloc(size) : 0;
    if (!file_buf)
    {
        f_close(&f);
        return size < 32 ? -2 : -4;
    }
    f_read(&f, FILE_BUF, size, &n);
    f_close(&f);
    if (n != size)
        return -1;
    r = (FILE_BUF[0] == 'B' && FILE_BUF[1] == 'M') ? parse_bmp(FILE_BUF, size, s, info) : parse_tga(FILE_BUF, size, s, info);
    if (r)
        return r;
    return s->w > 0 && s->h > 0 ? 0 : -2;
}

int pic_backdrop(const char *name, jo_color *out, int pitch, int scr_w, int scr_h, int style, jo_color bg)
{
    src_img s;
    char info[40];
    int r, x, y, dx0, dy0, dw, dh;

    r = load_src(name, &s, info);
    if (r)
        return release(r);
    switch (style)
    {
    case PIC_FILL:                  /* cover the screen, keeping the proportions: the overflow is cut */
    case PIC_FIT:                   /* inside the screen, keeping the proportions */
        dw = scr_w;
        dh = s.h * scr_w / s.w;
        if ((style == PIC_FIT) == (dh > scr_h))
        {
            dh = scr_h;
            dw = s.w * scr_h / s.h;
        }
        break;
    case PIC_STRETCH:
        dw = scr_w;
        dh = scr_h;
        break;
    default:                        /* PIC_CENTRE, PIC_TILE: 1:1 */
        dw = s.w;
        dh = s.h;
        break;
    }
    if (dw < 1)
        dw = 1;
    if (dh < 1)
        dh = 1;
    dx0 = style == PIC_TILE ? 0 : (scr_w - dw) / 2;
    dy0 = style == PIC_TILE ? 0 : (scr_h - dh) / 2;
    for (y = 0; y < scr_h; y++)
    {
        jo_color *row = out + y * pitch;
        int ry = y - dy0, sy;

        if (style == PIC_TILE)
            sy = y % s.h;
        else if (ry < 0 || ry >= dh)
        {
            for (x = 0; x < scr_w; x++)
                row[x] = bg;
            continue;
        }
        else
            sy = ry * s.h / dh;
        for (x = 0; x < scr_w; x++)
        {
            int rx = x - dx0;

            if (style == PIC_TILE)
                row[x] = pixel(&s, x % s.w, sy);
            else if (rx < 0 || rx >= dw)
                row[x] = bg;
            else
                row[x] = pixel(&s, rx * s.w / dw, sy);
        }
    }
    return release(0);
}

int pic_load(const char *name, jo_color *out, int max_w, int max_h, int *out_w, int *out_h, char *info)
{
    src_img s;
    int r, dw, dh, x, y;

    r = load_src(name, &s, info);
    if (r)
        return release(r);
    dw = max_w;                     /* fit, keeping the proportions */
    dh = s.h * max_w / s.w;
    if (dh > max_h)
    {
        dh = max_h;
        dw = s.w * max_h / s.h;
    }
    if (dw < 1)
        dw = 1;
    if (dh < 1)
        dh = 1;
    for (y = 0; y < dh; y++)
    {
        int sy = y * s.h / dh;

        for (x = 0; x < dw; x++)
            out[y * dw + x] = pixel(&s, x * s.w / dw, sy);
    }
    *out_w = dw;
    *out_h = dh;
    return release(0);
}
