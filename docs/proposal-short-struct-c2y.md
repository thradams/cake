# short struct: a type for the common initial members of related structs

| | |
|---|---|
| Document number | N3xxx (to be assigned) |
| Date | 2026-12-06 |
| Author | [author] |
| Project | ISO/IEC 9899:202y (C2y) |
| Target | Language: structure specifiers, pointer conversions, member access |
| Implementation | Cake 1.1.7 (`short struct` extension) |

## 1. Summary

This paper proposes a new kind of structure declaration, `short struct`, that names a
set of structures already defined and has, as its members, the initial members that all
of them share. The type is *abstract*: it has no objects and is used only through
pointers.

```c
struct box    { int type; int w, h; };
struct circle { int type; int r; };

short struct shape {
    struct box;
    struct circle;
};
```

`struct shape` has one member, `type`. A pointer to `struct box` or to `struct circle`
converts implicitly to a pointer to `struct shape`. The program reads the common members
to find out which structure the object is, and converts back with a cast. There are no
objects of type `struct shape`: only pointers to it.

```c
int area(struct shape* p)
{
    if (p->type == 1)
    {
        struct box* b = (struct box*) p;
        return b->w * b->h;
    }
    struct circle* c = (struct circle*) p;
    return 3 * c->r * c->r;
}
```

The feature tells the compiler what C programs that use this idiom already know but cannot
say: which structures are related, and which members they have in common.

Appendix A has a complete program.

### 1.1 The concept: abstract struct

A short struct is an *abstract struct*: a structure type that describes what a set of real
structures have in common, but is never itself the type of a real object.

- **No concrete object.** Every object reached through a `struct shape*` is a `struct box`
  or a `struct circle`. An object of type `struct shape` would hold only the common members
  and could be neither of them, so none can be created: no variables, members, compound
  literals or copies of its value.
- **Close to an incomplete type.** Like an incomplete type, it is used only through
  pointers, and pointer arithmetic is not allowed, because the size of the real object is
  not known. Function declarations can name it by value, as with an incomplete type; the
  definition and the call are checked.
- **But its members are known.** Unlike an incomplete type, the common initial members can
  be read and written through a pointer, and `sizeof`, `_Alignof` and `offsetof` give the
  layout of that common part.
- **Only `short` in the definition.** `short struct` is written once, in the definition with
  the list. A forward declaration is `struct shape;`, and every other use is `struct shape`.

In short, an abstract struct is an incomplete type whose members are known:

| | Incomplete type | Abstract struct |
|---|---|---|
| Objects, members, compound literals, copies | no | no |
| Pointers to it | yes | yes |
| Pointer arithmetic | no | no |
| Parameter or return in a declaration | yes | yes |
| Parameter or return in a definition | no | no |
| Members known, `p->m` | no | yes |
| `sizeof`, `_Alignof`, `offsetof` | no | yes, the common part |
| Can become complete later | yes | no |

## 2. Motivation

### 2.1 The idiom

Several structures begin with the same members. A pointer to any of them is passed around
as a pointer to a "base", and the code reads a tag in the common part to find the real type:

- `struct sockaddr`, `sockaddr_in`, `sockaddr_in6` (POSIX), selected by `sa_family`;
- `VkBaseInStructure` and the `Vk*CreateInfo` structures (Vulkan), with `sType` and `pNext`;
- `PyObject` and the structures that begin with `PyObject_HEAD` (CPython);
- `GTypeInstance` and the structures that begin with it (GObject);
- messages, events, tokens and syntax tree nodes in most C code bases.

### 2.2 What the language offers today

**A union of the structures.** The guarantee about the *common initial sequence* of the
members of a union lets the program read a common member of any of the structures
through the union. It applies only where a declaration of the completed union type is
visible, it needs one place that knows every structure, the union is as large as the
largest structure, and it does not help a function that receives a pointer to one of the
structures.

**A base structure as first member.** `struct circle { struct base b; int r; };` is
well defined: a pointer to a structure object, suitably converted, points to its initial
member, and the reverse. It is the strongest alternative today. The cost is that the common
members are reached as `c.b.type` in the derived structures, the conversion is a cast in
both directions, and the set of structures that may be behind a `struct base*` is not
stated anywhere.

**An intrusive base and `container_of`.** The base structure is embedded at any position,
and the outer structure is recovered by subtracting the offset of the member:

```c
#define container_of(ptr, type, member) \
    ((type*)((char*)(ptr) - offsetof(type, member)))

struct node   { int type; };
struct circle { int r; struct node node; };

struct circle* c = container_of(p_node, struct circle, node);
```

This is the pattern of intrusive lists and trees (the Linux kernel, for example). It is
general, but every structure must be written to contain the base, the recovery is pointer
arithmetic on `char*`, and nothing checks that `p_node` is really the member `node` of a
`struct circle` (see 5.1).

**An unrelated base structure.** Code declares `struct base { int type; }` and casts
`struct circle*` to `struct base*`, where `struct circle` repeats `int type;` instead of
containing a `struct base`. This is common practice, but the two types are not related in
the language. Reading `p->type` through the `struct base*` accesses an object whose type is
`struct circle` with a member access of `struct base`, which the language does not define,
and optimizers may assume that the two pointers do not alias.

**`void*`.** It removes the type from the interface.

### 2.3 What is missing

1. A way to say that a pointer may point to one of a closed set of structures.
2. A check that the common members are the same in all of them: a member added in one
   structure, or a type changed, breaks the program without a diagnostic.
3. A defined meaning for reading a common member through the pointer to the "base", with
   the flat member names of the real structures.

## 3. Proposal

### 3.1 Syntax

```
struct-or-union-specifier:
    struct-or-union attribute-specifier-sequence(opt) identifier(opt) { member-declaration-list }
    struct-or-union attribute-specifier-sequence(opt) identifier
    short struct attribute-specifier-sequence(opt) identifier(opt) { short-struct-list }

short-struct-list:
    short-struct-entry
    short-struct-list short-struct-entry

short-struct-entry:
    struct identifier ;
```

`short` is already a keyword. In C23, `short` together with a structure specifier is a
constraint violation (it is not one of the valid lists of type specifiers), so the new form
gives a meaning to a program that is not valid today. The type is referred to in the usual
way, `struct shape`, and its tag is in the namespace of structure tags.

Inside a `short struct`, `struct box;` is not a member declaration: it names a structure of
the list. (As a member declaration of an ordinary structure, a declaration with a tag and
no declarator is not valid C; some implementations accept it as a tagged anonymous member.
That meaning does not apply here.)

### 3.2 Constraints

1. Each entry names a structure type that is complete at that point. It can be a short
   struct (3.4.7), but not a union.
2. The structure types named by the entries are distinct.
3. The structures named by the entries have at least one common initial member (3.3).
4. A short struct type, or an array of it, shall not be the type of an object, of a
   compound literal, of a structure or union member, or of a parameter or the return
   value in a function definition, and a value of it shall not be copied (initialization,
   assignment, argument, return). As with an incomplete type, a function declaration
   that is not a definition can have a parameter or return of a short struct type: such a
   function cannot be defined, and a call to it copies a value, so it is diagnosed there. An entry of a short struct list is not a member, so a
   short struct can be listed in another one (3.4.7).
5. A pointer to a short struct type shall not be an operand of pointer arithmetic: the
   additive operators `+` and `-` (including the difference of two pointers), the
   subscript operator `[]`, the increment and decrement operators, and `+=` and `-=`.
6. A pointer to a short struct type and a pointer to a structure type are converted
   implicitly only in the case of 3.4.3 (upcast).
7. `short` is written only in the definition, the one with the short-struct-list: the
   syntax has no form of `short struct` without the list, so `short struct shape;` and
   `short struct shape* p;` are not valid. A forward
   declaration is `struct shape;`, and every other use of the type is `struct shape`; the
   type is incomplete until its definition.

### 3.3 Common initial members

Let S1, ..., Sn be the structures named by the entries, where an entry that is a short
struct stands for the structures of its own list (3.4.7). Their *common initial members* are
the longest sequence of members, starting from the first member, such that at each position
the members of S1, ..., Sn

- have the same name,
- have compatible types (qualified types are compatible only if they are identically
  qualified), and
- are not bit-fields,

and the corresponding members are at the same offset.

This is stricter than the *common initial sequence* of union members in two ways: the
names must be the same, because the members are reached by name through the short struct,
and bit-fields are excluded. Without implementation extensions, members with compatible
types in the same initial positions are at the same offsets. The offset condition matters
only when a structure is affected by something outside the standard, such as `#pragma pack`
or a packed attribute: at a position where the offsets differ, the common initial members
end.

### 3.4 Semantics

#### 3.4.1 The type

`struct shape` is an *abstract* structure type. It has some similarity with an incomplete
type: there is no concrete object of it, and it is used only through pointers. The
difference is that its members are known: they are the common initial members, in order.

Every object behind a pointer to `struct shape` is an object of one of the listed
structures. An object of type `struct shape` itself would hold only the common members and
could never be any of them, so it is not allowed (3.4.6).

The places where the standard requires a complete type are treated as follows:

| Use | Incomplete type | Short struct |
|---|---|---|
| Object, array element, member, compound literal | not allowed | not allowed (3.2.4) |
| Parameter or return value of a function definition | not allowed | not allowed (3.2.4) |
| Parameter or return value of a declaration | allowed | allowed (3.2.4) |
| Lvalue conversion (copy of the value) | not allowed | not allowed (3.2.4) |
| Pointer arithmetic, `[]`, `++`, `--` | not allowed | not allowed (3.2.5) |
| Member access `p->m`, `(*p).m` | not allowed | allowed (3.4.2) |
| `sizeof`, `_Alignof`, `offsetof` | not allowed | allowed |

Its size and alignment are those of a structure with only the common members, so it can be
smaller and less strictly aligned than every structure in its list. `sizeof`, `_Alignof` and
`offsetof` give that layout: the layout of the common part. Pointer arithmetic is not
allowed because it would step by that size, while the objects behind the pointer are larger.

#### 3.4.2 Member access

If `E` is a pointer to `struct shape` that points to an object of one of the listed
structures, `E->m`, where `m` is a common initial member, designates the member `m` of that
object, with the type of that member. The same applies to `(*E).m`. Members that are not
common initial members are not members of `struct shape`.

This is the rule that makes the access defined: the lvalue `E->m` designates a member of the
actual object, so the access is to an object of the member's type through an lvalue of the
same type.

#### 3.4.3 Upcast: implicit

A pointer to a listed structure, possibly qualified, converts implicitly to a pointer to the
short struct, with at least the same qualifiers on the pointed-to type, in simple
assignment, initialization, argument passing and `return`. The result points to the same
object (it compares equal to the original pointer converted to `void*`).

```c
struct circle c = { 2, 1 };
struct shape* p = &c;                /* ok */
const struct shape* q = &c;          /* ok: qualifier added */
```

The conversion applies to the first level of pointers only: `struct circle**` does not
convert implicitly to `struct shape**`, as `int**` does not convert to `const int**`.

#### 3.4.4 Downcast: explicit

The conversion from a pointer to the short struct to a pointer to a listed structure requires
a cast. The implicit conversion is a constraint violation. So is an implicit conversion
between a pointer to the short struct and a pointer to a structure that is not listed.

```c
struct circle* c1 = (struct circle*) p;  /* ok */
struct circle* c2 = p;                   /* constraint violation */
```

The cast itself is a conversion between pointers to object types, which is defined as today.
Accessing the result as `struct circle` is defined if the object is a `struct circle`. The
language does not say how the program finds this out: there is no discriminator. The program
reads the common members and decides.

The conversions to and from `void*` and the null pointer constant are not affected.

#### 3.4.5 Cast to a structure that is not listed

A cast between a pointer to the short struct and a pointer to a structure that is not in its
list is allowed in both directions, as any cast between pointers to structure types.

Recommended practice: implementations should issue a diagnostic, since such a structure
cannot be the type of the object behind a pointer to the short struct.

#### 3.4.6 No objects and no copies

By constraint 4, a short struct is abstract. These are constraint violations:

```c
struct shape global;                 /* object */
struct shape array[2];               /* array of objects */
struct holder { struct shape s; };   /* member */
struct shape f(void) { ... }         /* return by value in a definition */
int g(struct shape s) { ... }        /* parameter by value in a definition */
```

and so are `(struct shape){ 0 }`, `*p1 = *p2;` and `f(*p)`, where `p`, `p1` and `p2` are
pointers to `struct shape`. By constraint 5, `p + 1`, `p[i]`, `++p` and `p1 - p2` are also
constraint violations.

There are two reasons. An object of a short struct type would hold only the common members,
so it could not be any of the listed structures, and a pointer to it could not be converted
back to one of them. And copying from an object reached through a `struct shape*`, which is
in fact a larger structure, would take the common part only (slicing), which is almost
always a mistake.

#### 3.4.7 A short struct in the list of a short struct

An entry can name a short struct. The object behind a pointer to a short struct is always an
object of one of the real structures, so a short struct in the list stands for the
structures of its own list, and the rules apply to them:

```c
short struct shape { struct box; struct circle; };
short struct any   { struct shape; struct triangle; };

struct box b = { 1, 3, 4 };
struct shape* ps = &b;
struct any* pa1 = ps;                     /* ok: shape is listed in any */
struct any* pa2 = &b;                     /* ok: box is listed in shape, listed in any */
struct shape* ps2 = (struct shape*) pa1;  /* downcast to the nested short struct */
struct box* pb = (struct box*) pa2;       /* downcast to a struct of the nested one */
```

- The common initial members of `any` are computed over the real structures (`box`,
  `circle`, `triangle`), with their offsets. They cannot be more than the common initial
  members of `shape`.
- A pointer to `shape`, or to any structure listed in `shape`, converts implicitly to a
  pointer to `any`. The conversion from `any*` to `shape*`, or to `box*`, needs a cast.
- A cast between `any*` and a pointer to a structure that is not in the list of `any`, or of
  a short struct in it, gets the diagnostic of 3.4.5.
- No cycle is possible: an entry must be complete before the short struct that lists it.

#### 3.4.8 Only listed structures convert implicitly

The implicit conversion needs the source structure to be in the list, with or without a tag.
Having the same list is not enough: another short struct with the same list is not listed,
so converting a pointer to it needs a cast.

```c
short struct shape { struct box; struct circle; };

int f(short struct { struct box; struct circle; } * p)
{
    return p->type;
}

struct box b = { 1, 2, 3 };
struct shape* ps = &b;
f(&b);     /* ok: box is listed */
f(ps);     /* error: shape is not listed, even with the same list */
```

A short struct without a tag replaces `void*` in an interface that accepts one of a few
structures. With `void f(void* p)` any pointer is accepted and the function has to trust
the caller. With an untagged short struct, the parameter says exactly which structures are
accepted, the call is checked, and no tag has to be declared and shared between the
caller and the function.

A short struct is never compatible with an ordinary structure, even one with the same tag
and the same members.

### 3.5 Unions

- **No `short union`.** Only `short struct` is proposed. `short union` remains a constraint
  violation, as in C23.
- **A union cannot be an entry.** All members of a union are at offset 0, so "the initial
  members" of a union is not a meaningful sequence, and an object behind a pointer to the
  short struct could never be a union. Constraint 3.2.1 excludes it.
- **A member of union type can be common.** If the listed structures have, at the same
  position, a member with the same name and a compatible union type, that member is a common
  initial member like any other:

  ```c
  union value { int i; float f; };
  struct a { int type; union value v; int x; };
  struct b { int type; union value v; double y; };
  short struct node { struct a; struct b; };   /* members: type, v */
  ```

- **A listed structure inside a union.** A pointer to a member of a union whose type is a
  listed structure is a pointer to that structure, so the upcast applies:

  ```c
  union all { struct a a; struct b b; };
  union all u = { 0 };
  struct node* p = &u.a;                       /* ok: upcast */
  ```

  The guarantee about the common initial sequence of union members is not changed. The two
  forms can be used together: the union holds the storage, the short struct is the type of
  the pointer that the code passes around.

### 3.6 Example of wording

In the subclause on structure and union specifiers, add:

> A *short struct specifier* declares a structure type whose members are the common initial
> members of the structure types named in its *short-struct-list*. Each name shall designate
> a complete structure type, and the named types shall be distinct. [3.3 as text.]

In the subclause on structure and union members (`.` and `->`), add 3.4.2. In the
subclause on simple assignment, add the pair of pointer types of 3.4.3 to the list of
allowed operands, and the constraints 3.2.4 and 3.2.5. In the subclause on types, add that a short
struct type is an *abstract* type: like an incomplete type it cannot be the type of an
object, but its members are known. The detailed text is left for a revision of this
paper.

## 4. What this proposal does not do

- It adds no discriminator and no runtime check.
- It adds no inheritance and no change of layout. Every listed structure keeps its layout.
- It does not change `union`.
- It does not allow entries that are unions or other non-structure types.

## 5. Alternatives

| Alternative | Comparison |
|---|---|
| A union of the structures | Needs one place that knows all the structures and a visible union; sizeof is the largest; does not apply to a pointer to one structure. |
| A base structure as first member | Well defined today. Common members are reached through the extra member (`c.b.type`); casts in both directions; the set of related structures is not stated. |
| An unrelated base structure and casts | No relation between the types; no checks; the member access is not defined. |
| Intrusive base and `container_of` | Every structure must contain the base; pointer arithmetic on `char*`; no check of the target type. It supports members at any offset and in several containers, which short struct does not. See 5.1. |
| `struct circle : shape` (C++ style) | Much larger change to the type system, and the coupling of 5.1. |
| `void*` parameter | Accepts any pointer; nothing is checked. An untagged short struct parameter lists the accepted structures (3.4.8). |
| `_Generic` | Selects on the static type, which is the base type at the point of use. |

### 5.1 Coupling: intrusive designs and inheritance compared with short struct

In an intrusive design, and in inheritance, the relation is declared *inside* each derived
structure. The derived structure names the base (a member `struct node node;`, or
`struct circle : shape`). That gives the same coupling in both cases:

- every derived structure depends on the base: its declaration needs the definition of the
  base, and a change in the base changes the layout of every derived structure;
- the set of derived structures is open and scattered: nothing in the program lists the
  structures that can be behind a `struct node*`;
- a structure that the program does not own (from a system header or another library)
  cannot join the hierarchy, because it cannot be edited to contain the base;
- the relation is decided when the structure is defined, and the structure carries it in
  every program that uses it, including those that never use the base.

With `container_of` there is also the cost of the conversion itself: it is pointer
arithmetic, the macro is not type checked by the language, and a wrong `type` or `member`
argument compiles and is undefined behavior at run time.

A short struct reverses the direction of the dependency. The relation is declared *outside*
the structures, by the code that needs it:

```c
/* image.h, owned by one library */
struct image { int kind; int width, height; unsigned char* pixels; };

/* sound.h, owned by another library */
struct sound { int kind; int rate; short* samples; };

/* asset.h, in the program that uses both: neither header is changed */
#include "image.h"
#include "sound.h"
short struct asset { struct image; struct sound; };   /* member: kind */
```

- **The listed structures are not changed.** They do not contain a base member, do not
  include a base header, and do not know that the short struct exists. Their layout and
  ABI are the same with or without it.
- **The dependency goes one way.** The short struct depends on the structures; the
  structures do not depend on the short struct. Removing the short struct changes nothing
  in them.
- **The set is closed and in one place.** The short struct lists every structure that can be
  behind a pointer to it, which the compiler uses to check the conversions (3.4.3, 3.4.4).
- **A structure can be in several short structs**, declared by different parts of the
  program for different purposes, without any of them knowing about the others.
- **Structures the program does not own can be listed**, as long as they share the initial
  members.
- **No pointer arithmetic.** The common members are at the start of the object, so the
  conversion keeps the address; there is no `char*` and no `offsetof` in user code.

The structures are still coupled in one way: they must keep the common initial members.
But this coupling is checked. If one of the structures changes so that a member is no
longer common, the short struct loses that member, and every use of it is a compile time
error (a member that is not found, or a short struct with no common initial member) instead
of a silent misread at run time.

What short struct does not replace: `container_of` works for a base at any offset and lets
one object be in several intrusive containers at the same time (one embedded node per
container). A short struct covers only the initial members, so it is an alternative to the
"base at the start" form of these designs, not to intrusive containers in general.

## 6. Implementation experience

`short struct` is implemented in the Cake compiler, version 1.1.7. Cake translates C to C,
so the implementation also shows how the feature maps to existing C:

- the generated code declares `struct shape { int type; };` with only the common members,
  and inserts the pointer cast at each implicit upcast; the output is compiled by any C
  compiler, and the sizes agree (`sizeof(struct shape) == sizeof(int)` is checked at
  compile time in the tests);
- the common initial members are computed with the offsets of the target, so `#pragma pack`
  and packed members are handled as in 3.3;
- the diagnostics are: an implicit conversion that is not an upcast (error); an entry that
  is not `struct name;` (error); an entry that is not complete (error); entries without a
  common initial member (error); an object, a member, a copy, a parameter or a return by
value of a short struct type, a compound literal of it, pointer arithmetic on a pointer to
it (error); a cast to
  a structure that is not listed (warning).

The tests used with Cake cover the upcast in assignment, initialization and arguments, the
downcast, access to the common members through a pointer, the objects and members that are
not allowed, the layout
with padding and with `pack`, every diagnostic, and a program that is translated, compiled
with a C compiler and run.

## 7. Open questions

1. **Compatibility with an ordinary structure.** A `short struct shape` and an ordinary `struct shape { int type; };` in another
   translation unit are not. Cake's output relies on the plain form having the same layout;
   making them compatible would let a header use the short form while old code uses the
   plain one.
2. **Bit-fields.** They are excluded. They could be allowed when the width and the position
   are the same.
3. **Syntax.** `short struct` was chosen because it needs no new keyword and reads as a
   reduced structure. Other spellings are possible.

## 8. Backward compatibility

`short` combined with a structure specifier is a constraint violation in C23, so the new
form does not change the meaning of any valid program.

## Appendix A. Complete example

A program with an array of shapes. Each element points to a `struct box` or to a
`struct circle`; the code uses the common member `type` to select the structure, and a cast
to reach its other members. `shape_as_box` and `shape_as_circle` are functions written by the
user, not part of this proposal: they return the pointer converted to the structure when
`type` matches, and a null pointer otherwise.

```c
#include <stdio.h>
#include <stdlib.h>

enum shape_type { SHAPE_BOX = 1, SHAPE_CIRCLE = 2 };

struct box {
    enum shape_type type;
    int w, h;
};

struct circle {
    enum shape_type type;
    int r;
};

/* the common initial members of box and circle: type */
short struct shape {
    struct box;
    struct circle;
};

struct box* box_create(int w, int h)
{
    struct box* p = malloc(sizeof *p);
    if (p)
    {
        p->type = SHAPE_BOX;
        p->w = w;
        p->h = h;
    }
    return p;
}

struct circle* circle_create(int r)
{
    struct circle* p = malloc(sizeof *p);
    if (p)
    {
        p->type = SHAPE_CIRCLE;
        p->r = r;
    }
    return p;
}

struct box* shape_as_box(struct shape* p)
{
    return p->type == SHAPE_BOX ? (struct box*) p : NULL;
}

struct circle* shape_as_circle(struct shape* p)
{
    return p->type == SHAPE_CIRCLE ? (struct circle*) p : NULL;
}

double shape_area(const struct shape* p)
{
    double area = 0;
    switch (p->type)
    {
    case SHAPE_BOX:
    {
        const struct box* p_box = (const struct box*) p;
        area = p_box->w * p_box->h;
    }
    break;
    case SHAPE_CIRCLE:
    {
        const struct circle* p_circle = (const struct circle*) p;
        area = 3.14159 * p_circle->r * p_circle->r;
    }
    break;
    }
    return area;
}

void shape_print(const struct shape* p)
{
    switch (p->type)
    {
    case SHAPE_BOX:
    {
        const struct box* p_box = (const struct box*) p;
        printf("box %d x %d, area %.2f\n", p_box->w, p_box->h, shape_area(p));
    }
    break;
    case SHAPE_CIRCLE:
    {
        const struct circle* p_circle = (const struct circle*) p;
        printf("circle r=%d, area %.2f\n", p_circle->r, shape_area(p));
    }
    break;
    }
}

int main(void)
{
    struct shape* shapes[3] = {
        box_create(2, 3),        /* struct box* -> struct shape*: implicit */
        circle_create(1),        /* struct circle* -> struct shape*: implicit */
        box_create(4, 5)
    };

    /* circles double the radius, boxes get wider */
    for (int i = 0; i < 3; i++)
    {
        if (shapes[i])
        {
            if (struct circle* p_circle = shape_as_circle(shapes[i]))
            {
                p_circle->r *= 2;
            }
            else if (struct box* p_box = shape_as_box(shapes[i]))
            {
                p_box->w += 1;
            }
        }
    }

    double total = 0;
    for (int i = 0; i < 3; i++)
    {
        if (shapes[i])
        {
            shape_print(shapes[i]);
            total += shape_area(shapes[i]);
        }
    }
    printf("total area %.2f\n", total);

    for (int i = 0; i < 3; i++)
    {
        free(shapes[i]);
    }

    return 0;
}
```

Output:

```
box 3 x 3, area 9.00
circle r=2, area 12.57
box 5 x 5, area 25.00
total area 46.57
```

The code that Cake generates for the short struct and for the implicit conversions:

```c
struct shape {
    unsigned int type;   /* the enum, lowered by Cake */
};

shapes[0] = (struct shape * )(box_create(2, 3));
shapes[1] = (struct shape * )(circle_create(1));
shapes[2] = (struct shape * )(box_create(4, 5));
```
