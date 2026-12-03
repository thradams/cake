/* C23 6.10.2p1 (constraint): #if needs an integer constant expression */
#if 1.0 // Error: floating constant in #if
#endif
