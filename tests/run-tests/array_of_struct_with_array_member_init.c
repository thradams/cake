struct s { int a[2]; int b; };
struct s t[2] = { { { 1 }, 2 } };

int main(void)
{
    return !(t[0].b == 2 && t[1].a[0] == 0);
}
