/*
   An extern declaration does not define the object:
   - extern const without initializer is not warned (48): the definition initializes it.
   - a block-scope extern of a global does not hide it (7): it is the same object.
*/

extern const int a;
const int a = 1;

int g;
extern const int h;

int f(void)
{
    extern int g;
    extern const int h;
    extern const int a;
    return g + h + a;
}
