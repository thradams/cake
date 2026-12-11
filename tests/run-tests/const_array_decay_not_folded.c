static const char t[2] = { 1, 2 };

int main(void)
{
    const char* p = (void*) t;
    return p[1] != 2;
}
