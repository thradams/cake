/* C23 floating constants: a hexadecimal-fractional-constant may omit the digits before the point */
static_assert(0x.8p1 == 1.0);
static_assert(0x.1p4 == 1.0);
static_assert(0x.Fp0 == 15.0 / 16);
static_assert(0x.8p1f == 1.0f);
static_assert(_Generic(0x.8p1, double: 1, default: 0));
static_assert(_Generic(0x.8p1f, float: 1, default: 0));
