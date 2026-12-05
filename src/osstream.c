/*
 *  This file is part of cake compiler
 *  https://github.com/thradams/cake 
*/


#pragma safety enable


#include <stdbool.h>
#include "osstream.h"
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <assert.h>
#include "cake_compat.h"

void ss_swap(struct osstream* a, struct osstream* b)
{
    struct osstream r = *a;
    *a = *b;
    *b = r;
}

void ss_clear(struct osstream* stream)
{
    if (stream->c_str)
        stream->c_str[0] = '\0';
    stream->size = 0;
}

void ss_close(_Dtor struct osstream* stream)
{
    free(stream->c_str);
}

static int reserve(struct osstream* stream, int size)
{
    int errorcode = 0;
    if (size > stream->capacity)
    {
        void* _Owner pnew = realloc(stream->c_str, ((size_t)size + 1) * sizeof(char));
        if (pnew)
        {
            stream->c_str = pnew; //lint 26 (realloc)
            stream->capacity = size;
            stream->c_str[size] = 0;
        }
        else
        {
            errno = ENOMEM;
            errorcode = 1;
        }
    }
    return errorcode;
}

int ss_vafprintf(struct osstream* stream, const char* fmt, va_list args)
{
    assert(fmt != 0);
    int size = 0;

    va_list tmpa = { 0 };

    va_copy(tmpa, args);

#if defined(_WIN32) && defined(__TINYC__)
    /* msvcrt vsnprintf returns -1 when the text does not fit, not the size it needs */
    size = _vscprintf(fmt, tmpa);
#else
    /* empty stream: c_str is NULL, so measure with a 0-sized buffer */
    char empty[1] = { 0 };
    if (stream->c_str)
        size = vsnprintf(stream->c_str + stream->size, stream->capacity - stream->size, fmt, tmpa);
    else
        size = vsnprintf(empty, 0, fmt, tmpa);
#endif

    va_end(tmpa);

    if (size <= 0)
    {
        return -1;
    }

    if (size >= INT_MAX - stream->size)
    {
        return -1;
    }

    if (reserve(stream, stream->size + size) != 0)
    {
        return -1;
    }
    
    assert(stream->c_str); //reserve does that

#if defined(__CATALINA__)
    // on Catalina, vsnprintf supports more C99 options than vsprintf
    if (reserve(stream, stream->size + size + 1) != 0)
    {
        return -1;
    }
    size = vsnprintf(stream->c_str + stream->size, size+1, fmt, args);
#else // defined(__CATALINA__)
#ifdef _WIN32
    size = vsprintf(stream->c_str + stream->size, fmt, args); //lint 35
#else
    size = vsprintf(stream->c_str + stream->size, fmt, args);
#endif
#endif // defined(__CATALINA__)
    if (size > 0)
    {
        stream->size += size;
    }
    return size;
}

/*
* Returns the character written. For fputc, a return value of EOF indicates an error
*/
int ss_putc(char ch, struct osstream* stream)
{
    if (stream->size == INT_MAX)
    {
        return EOF;
    }

    if (reserve(stream, stream->size + 1) != 0)
    {
        return EOF;
    }
    stream->c_str[stream->size] = ch; //lint 33
    stream->size++;

    return ch;
}

int ss_fprintf(struct osstream* stream, const char* fmt, ...)
{
    va_list args = { 0 };
    va_start(args, fmt);
    int size = ss_vafprintf(stream, fmt, args);
    va_end(args);

    return size;
}

const char* _Notnull empty_if_null(const char* _Opt s)
{
    return s ? s : "";
}
