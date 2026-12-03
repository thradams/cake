/* C23 6.5.10p2 (constraint): void * can be compared with a pointer to an object type, not to a function */
int g(void* p, void (*f)(void)) { return p == f; } // Error: void * == function pointer
