/* C23 6.4.4p2 (constraint): an integer constant must fit in some type */
#if 0x10000000000000000 // Error: integer constant too large
#endif
