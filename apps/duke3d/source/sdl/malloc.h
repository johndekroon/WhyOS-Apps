/*
 * The game asks for this where a Mac has it in stdlib.h, and calls these without
 * saying what they return: on a computer with 64-bit pointers that cuts them off.
 */
#ifndef DUKE3D_MALLOC_H
#define DUKE3D_MALLOC_H
#include <stdlib.h>
void *kmalloc(size_t n);
void *kkmalloc(size_t n);
void kkfree(void *p);
#endif
