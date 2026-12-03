/* C23 iteration statements (constraint): a for declaration declares only objects with auto or register storage */
void g(void)
{
    for (static int i = 0; i < 1; i++); // Error: static in for declaration
    for (int f(void); ; ) break;        // Error: function in for declaration
}
