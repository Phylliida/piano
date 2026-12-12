/* What synth/ uses of <string.h>, for the WebAssembly build. */
#ifndef SOUND_STRING_H
#define SOUND_STRING_H

#include <stddef.h>

void *memcpy(void *, const void *, size_t);
void *memmove(void *, const void *, size_t);
void *memset(void *, int, size_t);
int memcmp(const void *, const void *, size_t);

#endif
