#pragma safety enable

/* inside a _Dtor function the object may be partially built: a pointer member may be null even if _Notnull */

void free(void* _Owner _Opt p);

struct X { char* _Notnull _Owner text; };

void x_destroy(_Dtor struct X* p)
{
    char c = *p->text; //lint 33
    free(p->text);
}

void x_destroy_tested(_Dtor struct X* p)
{
    if (p->text)
    {
        char c = *p->text; /* ok */
    }
    free(p->text);
}

void through_plain(const struct X* p)
{
    char c = *p->text; /* ok: not a _Dtor, the _Notnull member is non-null */
}
