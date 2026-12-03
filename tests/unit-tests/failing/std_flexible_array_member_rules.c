/* C23 6.7.2.1p3 (constraint): a flexible array member is the last member of a struct
   with more than one named member, and such a struct is not a member or an array element */
struct A { int n; int a[]; int b; }; // Error: flexible array member not last
struct B { int a[]; };               // Error: flexible array member is the only member
struct C { int n; int a[]; };
struct C arr[2];                     // Error: array of struct with flexible array member
struct D { struct C c; int x; };     // Error: member with flexible array member
