//https://www.open-std.org/jtc1/sc22/wg14/www/docs/n3029.htm

/* constants that do not fit in int keep the type of their expression */
enum big {
    small = 1,
    max_ull = 0xFFFFFFFFFFFFFFFFULL,
    max_ll = 0x7FFFFFFFFFFFFFFFLL
};

int main() {
    static_assert(small == 1);
    static_assert(max_ull == 0xFFFFFFFFFFFFFFFFULL);
    static_assert(sizeof(max_ull) == sizeof(unsigned long long));
    static_assert(sizeof(max_ll) == sizeof(long long));
    static_assert(sizeof(enum big) >= sizeof(long long));
}
