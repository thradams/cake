/* C23 6.5.3.4p1 (constraint): the operand of ! shall have scalar type */
struct S { int a; };
int g(struct S s) { return !s; } // Error: ! on a struct
