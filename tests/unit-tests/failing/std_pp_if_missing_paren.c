/* C23 6.10.2: a #if expression with an unbalanced ( is a syntax error */
#if (1 // Error: missing )
#endif
