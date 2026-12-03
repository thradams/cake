#pragma safety enable

/* `_Opt struct X* p` is error 2410 (not a parameter's top level); through a plain pointee a _Notnull member stays non-null */

struct X
{
    char* _Notnull p_not_opt;
};

void through_plain(struct X* p)
{
    *p->p_not_opt = 'a'; // ok: pointee has no _Opt taint, member stays non-null by contract
}

void destroy_x1(_Dtor _Opt struct X* p) { (void)p; } //lint 2410
void destroy_x2(_Dtor struct X* p) { (void)p; }

/* _View taints members the same way for ownership: every _Owner member of a _View object is a view */
