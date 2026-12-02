// C23 nullptr / nullptr_t constraints (6.5.8, 6.5.9, 6.5.15, 6.5.16.1)

typedef typeof(nullptr) nullptr_t;

void f(int* p, nullptr_t n)
{
    bool b = 0;

    // nullptr_t converts only to pointer, bool or nullptr_t
    int i1 = nullptr; //lint 950
    nullptr_t n2 = 0;
    nullptr_t n3 = p; //lint 950
    nullptr_t n4 = n;
    b = nullptr; //lint 49

    // relational operators do not accept nullptr_t
    b = (p < nullptr); //lint 2270
    b = (nullptr < nullptr); //lint 2270
    b = (n >= n); //lint 2270

    // equality is fine
    b = (p == nullptr);
    b = (n == 0);
    b = (nullptr == nullptr);
    b = (n != p);

    int* q = 1 ? nullptr : 0; //lint 950 1340
    q = 1 ? n : p;

    (void)i1; (void)n2; (void)n3; (void)n4; (void)q; (void)b;
}
