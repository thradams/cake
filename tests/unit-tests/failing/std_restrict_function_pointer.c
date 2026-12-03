/* C23 6.7.4.1p2 (constraint): restrict requires a pointer to an object type */
void (* restrict p)(void); // Error: restrict on a pointer to function
