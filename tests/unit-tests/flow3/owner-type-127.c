#pragma safety enable


void destroy(char* _Owner x);
char   * _Notnull _Owner  get();

int main()
{
  destroy(get());
}
