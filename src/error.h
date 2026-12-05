/*
 *  This file is part of cake compiler
 *  https://github.com/thradams/cake
*/

#pragma once
#include <stddef.h>
#include "cake_compat.h"

typedef int errno_t;

 #if defined(__CAKE__) || __STDC_VERSION__ >= 202311L
 #define FALLTHROUGH [[fallthrough]]
#define NODISCARD [[nodiscard]]
 #else
 #define FALLTHROUGH ((void)0)
#define NODISCARD
 #endif
 
#ifndef __CAKE__

/*emulation of c2y _Countof*/
#ifndef _Countof
#define _Countof(A) (sizeof(A)/sizeof((A)[0]))
#endif

/*emulation of cake try catch using macros*/
#define try  
#define catch if (0) catch_label:
#define throw do { throw_break_point(); goto catch_label;}while (0)

#endif

const char* _Notnull get_posix_error_message(int error);
int windows_error_to_posix(int i);

/* doubles capacity up to 1024, then grows 50% (starting at initial), clamped to the maximum for elem_size; returns capacity itself if already at the maximum */
int grow_int(int capacity, int initial, size_t elem_size);

void throw_break_point();
void bug();
