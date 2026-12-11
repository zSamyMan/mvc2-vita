#pragma once

#include <stdint.h>

static_assert(sizeof(int) == 4, "GekkoNet's 32-bit types are ints");

typedef uint8_t u8;
typedef uint16_t u16;
typedef unsigned int u32;    // not uint32_t: newlib's is long, unlike the public API's ints
typedef uint64_t u64;

typedef int8_t i8;
typedef int16_t i16;
typedef int i32;
typedef int64_t i64;

typedef float f32;
typedef double f64;

typedef int Frame;
typedef int Handle;
