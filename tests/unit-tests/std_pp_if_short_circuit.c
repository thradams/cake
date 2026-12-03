/* the operand of &&, || or ?: that is not evaluated cannot cause division by zero, also in #if */
#if 0 && (1 / 0)
#error "a"
#endif
#if (2 || 1 / 0) != 1
#error "b"
#endif
#if 1 ? 1 : (1 / 0)
#else
#error "c"
#endif
#if 0 && (1 % 0)
#endif
#if 1 ? 2 : 3 / 0
#endif
#if 0 ? 1 / 0 : 3
#endif
#if 0 && (1 || 1 / 0) && 2 / 0
#endif
