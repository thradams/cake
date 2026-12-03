/* C23 6.7.7.3p4: [*] is only allowed in declarations with function prototype scope */
void g(int a[*]) { } // Error: [*] in a function definition
