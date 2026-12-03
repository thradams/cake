/* C23 6.5.4.4p1 (constraint): sizeof is not applied to a function type */
int a = sizeof(void(void)); // Error: sizeof of a function type
