/* C23 6.7.2.1p5 (constraint): the width is not larger than the width of the type (1 for bool) */
struct S { bool b : 2; }; // Error: bit-field width exceeds bool
