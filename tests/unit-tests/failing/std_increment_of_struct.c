/* C23 6.5.2.4p1 (constraint): the operand of ++ shall have real or pointer type */
struct S { int a; };
void g(struct S s) { s++; } // Error: ++ on a struct
