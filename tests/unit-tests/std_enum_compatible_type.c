/* MSVC target: enum without fixed underlying type should be int, not unsigned int.
   C23 6.7.3.3: the compatible type is implementation-defined. gcc/clang pick unsigned int
   when no value is negative; MSVC always picks int (dialect_msvc_like_enum_type).
   Before the fix, for i686-pc-windows-msvc, m below was generated as "unsigned int m;". */

enum escapes { BELL = '\a', BACKSPACE = '\b', TAB = '\t',
               NEWLINE = '\n', VTAB = '\v', RETURN = '\r' };

enum months { JAN = 1, FEB, MAR, APR, MAY, JUN,
              JUL, AUG, SEP, OCT, NOV, DEC };
              /* FEB is 2, MAR is 3, etc. */
int main()
{
    enum months m = FEB;
    static_assert(FEB == 2);
    static_assert(_Generic(FEB, int: 1, default: 0));
    /* MSVC _Generic does not match an enum with int, so the type is checked by arithmetic */
    static_assert(sizeof(m) == sizeof(int));
#ifdef _MSC_VER
    static_assert((enum months)0 - 1 < 0); /* int */
    enum big { BIG = 0x80000000 }; //lint 107
    static_assert(BIG < 0);
    static_assert((enum big)0 - 1 < 0);
#else
    static_assert((enum months)0 - 1 > 0); /* unsigned int */ //lint 51
#endif
}
