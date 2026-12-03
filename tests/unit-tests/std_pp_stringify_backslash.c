/* C23 6.10.5.2p2: a \ is inserted only before " and \ of a string literal or character constant.
   The \ in @\n below is outside any literal, so the result is ": @\n" (the standard example) */
#define str(s) # s
static_assert(sizeof(str(: @\n)) == sizeof(": @\n"));
static_assert(str(: @\n)[3] == '\n');

/* inside literals " and \ are still escaped */
static_assert(sizeof(str("a\n")) == sizeof("\"a\\n\""));
static_assert(sizeof(str('\'')) == sizeof("'\\''"));
static_assert(sizeof(str(u8"\\")) == sizeof("u8\"\\\\\""));
