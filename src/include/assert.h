/*
 *  This file is part of cake compiler
 *  https://github.com/thradams/cake
*/

#ifdef CAKE_HEADERS

    /* no include guard, like the standard assert.h */
    #undef assert

    #define __STDC_VERSION_ASSERT_H__ 202311L

    /* C23 7.2.1.1: on failure the target's libc reports to stderr and calls abort */
    #ifdef NDEBUG
        #define assert(...) ((void)0)
    #elif defined(_WIN32)
        [[noreturn]] void _assert(const char* message, const char* file, unsigned line);
        #define assert(...) ((__VA_ARGS__) ? (void)0 : _assert(#__VA_ARGS__, __FILE__, __LINE__))
    #elif defined(__APPLE__)
        [[noreturn]] void __assert_rtn(const char* function, const char* file, int line, const char* expression);
        #define assert(...) ((__VA_ARGS__) ? (void)0 : __assert_rtn(__func__, __FILE__, __LINE__, #__VA_ARGS__))
    #else
        [[noreturn]] void __assert_fail(const char* expression, const char* file, unsigned int line, const char* function);
        #define assert(...) ((__VA_ARGS__) ? (void)0 : __assert_fail(#__VA_ARGS__, __FILE__, __LINE__, __func__))
    #endif

    #if __STDC_VERSION__ < 202311L
        #define static_assert _Static_assert
    #endif

#else
    #include_next <assert.h>
#endif
