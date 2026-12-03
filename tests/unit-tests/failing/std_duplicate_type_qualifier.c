/* C23 6.7.3p6: a repeated qualifier behaves as if it appeared once: no error */
const const int cc = 1;
volatile volatile int vv;
