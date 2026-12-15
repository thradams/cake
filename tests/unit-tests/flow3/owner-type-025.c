struct X { const char* _Notnull _Owner text; };
void destroyX(struct X x) 
{
	(void)(x.text == 0);
} //lint 29

int main() 
{
}
