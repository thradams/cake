/* C23 6.10.2: in #if, sizeof is an identifier (replaced by 0), so "0(int)" is a syntax error */
#if sizeof(int) // Error: invalid #if expression
#endif
