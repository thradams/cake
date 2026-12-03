/* C23 6.7.13.6p1 (constraint): fallthrough appertains only to a null statement */
[[fallthrough]] int x; // Error: fallthrough on a declaration
