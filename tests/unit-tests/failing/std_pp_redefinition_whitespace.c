/* C23 6.10.5p2 (constraint): a redefinition must have the same replacement list, white space included */
#define A (1-1)
#define A (1 - 1) // Error: different white space
