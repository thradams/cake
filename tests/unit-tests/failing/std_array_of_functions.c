/* C23 6.7.7.3p2 (constraint): the element type shall not be a function type */
int a[2](void); // Error: array of functions
