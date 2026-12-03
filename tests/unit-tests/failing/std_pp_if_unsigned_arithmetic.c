/* C23 6.10.2 (conditional inclusion): in #if, signed integers act as intmax_t and unsigned as uintmax_t,
   so -1 is converted to UINTMAX_MAX here */
#if !(-1 > 0u)
#error "-1 > 0u must be true in #if"
#endif
#if (0u - 1) != 18446744073709551615u
#error "unsigned wrap in #if"
#endif
