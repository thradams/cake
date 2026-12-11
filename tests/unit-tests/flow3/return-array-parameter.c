#pragma safety enable

/* an array parameter is a pointer: returning it is not returning a local */

char* f(char buffer[2])
{
    buffer[0] = 0;
    return buffer;
}
