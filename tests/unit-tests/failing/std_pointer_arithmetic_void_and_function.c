/* C23 6.5.6p2 (constraint): pointer arithmetic needs a pointer to a complete object type */
void* g(void* p) { return p + 1; } // Error: arithmetic on void *
void (*h(void (*p)(void)))(void) { return p + 1; } // Error: arithmetic on function pointer
