#pragma safety enable


struct Y {
  char * _Notnull _Owner p0;
  int * _Notnull _Owner p2;
  double i2;
};

struct X {
  char * _Notnull _Owner text;
  int * _Notnull _Owner p1;
  int i;
  struct Y  * _Notnull pY;
};

int main() {   
   struct X x = {0};   
   compile_assert(x.text == 0);
   compile_assert(x.p1 == 0);
   compile_assert(x.i == 0);
   compile_assert(x.pY == 0);
}
