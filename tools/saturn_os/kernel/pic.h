/* Saturn OS: picture loader (public domain) */
#ifndef SATURN_OS_PIC_H
#define SATURN_OS_PIC_H

#include <jo/jo.h>
#include "ff.h"

/* loads a BMP or TGA, scaled to fit max_w x max_h, into out (jo_color).
   0, or < 0: -1 can't read, -2 unsupported kind, -3 file cut short, -4 too big */
int pic_load(const char *name, jo_color *out, int max_w, int max_h, int *out_w, int *out_h, char *info);

#endif
