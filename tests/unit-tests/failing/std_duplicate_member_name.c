/* C23 6.7.2.1 / 6.2.1: two members of one struct cannot have the same name */
struct S { int a; int a; }; // Error: duplicate member a
