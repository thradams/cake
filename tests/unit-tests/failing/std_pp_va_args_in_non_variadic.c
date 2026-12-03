/* C23 6.10.5.1p2 (constraint): __VA_ARGS__ only in a macro with ... */
#define I __VA_ARGS__ // Error: __VA_ARGS__ outside a variadic macro
