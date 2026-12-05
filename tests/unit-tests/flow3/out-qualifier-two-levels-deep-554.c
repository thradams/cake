#pragma safety enable

/* issue #554: _Out (and _Clear/_Dtor/_Uninitialized) qualifies the parameter's direct pointee; deeper it is error 1940 */

#include <stdlib.h>

void f(_Out char* _Owner* r); //lint 1940
void g(char* _Owner _Out* r) { *r = malloc(1); }

int main(void)
{
    char* _Owner p;
    g(&p);
    free(p);
}
