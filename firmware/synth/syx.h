/* DX7 voice files (.syx): what a DX7 sends when it is asked for its voices,
 * and what the collections of its sounds are kept in. There are two kinds,
 * 32 voices of 128 bytes each and one voice of 155 bytes, and a file may
 * hold several of either, one after another.
 *
 * A file is not trusted. Nothing is read beyond its length, and every
 * number in it is brought into its range, so that what comes out is always
 * a patch that fm_program() takes. */
#ifndef PIANO_SYX_H
#define PIANO_SYX_H

#include <stddef.h>

#include "fm.h"

#define SYX_BANK    32      /* the voices in a file of the first kind */

typedef enum {
    SYX_SUM_OK,
    SYX_SUM_BAD,            /* the file's checksum is not what its bytes come to */
    SYX_SUM_NONE,           /* the file ends before its checksum, or never had one */
} syx_sum_t;

/* Voices that were found in a file. They stay where they are: the file's
 * bytes must be kept for as long as this is used. */
typedef struct {
    const uint8_t *data;    /* the first voice's first byte */
    int     voices;         /* 32 or 1 */
    int     size;           /* the bytes of one voice: 128 or 155 */
    syx_sum_t sum;
} syx_t;

/* Look for the first voices in `len` bytes. Returns how many of the bytes
 * that used up, so that the next can be looked for after them; 0, and *x is
 * not touched, if there are none.
 *
 * Whatever stands before them is passed over. Voices are taken with a wrong
 * checksum too, and x->sum says that it is wrong, but not if the file ends
 * before the last of them does. A file of 4096 bytes that does not begin
 * as a DX7 sends is taken for 32 voices with nothing around them. */
size_t syx_find(syx_t *x, const uint8_t *file, size_t len);

/* Voice n, from 0, as a patch. Its name is without the spaces before and
 * after it, and `press`, which a DX7 does not have, is 0 for every
 * operator. False, and *p is not touched, if there is no voice n. */
bool syx_patch(const syx_t *x, int n, fm_patch_t *p);

#endif
