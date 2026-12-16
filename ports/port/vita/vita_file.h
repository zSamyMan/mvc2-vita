/* vita_file.c: the card's files with as few requests as can be (each one cost 50 to 800 ms on a slow, busy card) */
#ifndef VITA_FILE_H
#define VITA_FILE_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* a file to read as a stream, opened with sceIoOpen alone (newlib's fopen asks sceIoGetstat first: a second request
   to the card for each open) and unbuffered (a read whole into the caller's memory in one request). NULL: not there */
FILE* vita_fopen_read(const char* path);

/* a whole file in one read into a malloc'd block (*n its size); NULL: not there or no memory */
uint8_t* vita_read_whole(const char* path, size_t* n);

/* exactly n bytes of a file's start into buf, in one read: 1 when all were read */
int vita_read_into(const char* path, void* buf, size_t n);

/* path written with data on the card writer's thread (the game's thread never waits on the card for it): a copy is
   kept, and a later request for the same file before it is written replaces it. atomic: written to path.new, then
   put in place of path (a write cut short leaves the old file whole) */
void vita_write_later(const char* path, const void* data, size_t len, int atomic);
/* the same with a malloc'd block of the caller's, kept (and freed) by the writer instead of copied: a capture's
   megabytes not held twice */
void vita_write_later_own(const char* path, void* data, size_t len, int atomic);

/* 1 while a write of path is waiting or under way */
int vita_write_pending(const char* path);

/* every waiting write done before this returns */
void vita_write_flush(void);

#endif
