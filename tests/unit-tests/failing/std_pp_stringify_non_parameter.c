/* C23 6.10.5.2p1 (constraint): # in a function-like macro is followed by a parameter */
#define G(x) #y // Error: # not followed by a parameter
