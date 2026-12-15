//external var problem

#pragma safety enable



struct X {
    char* p;
};


int condition;

void f1()
{
    int i;
    try
    {
        if (condition) {
            i = 1;
            throw;
        }
        if (condition) {
            throw;
        }
    }
    catch
    {
        return;
    }

}

void f2()
{
    int i;
    try
    {
        if (condition) {
            i = 1;
            throw;
        }
        if (condition) {
            throw;
        }
    }
    catch
    {        
    }

}

void f2()
{
    int i;
    try
    {
        if (condition) {
            i = 1;
            throw;
        }
        if (condition) {
            throw;
        }
        i = 0;
    }
    catch
    {        
    }

}

void f3()
{
    int i;
    try
    {
        if (condition) {
            i = 1;
            throw;
        }
        if (condition) {
            throw;
        }
        i = 0;
        return;
    }
    catch
    {        
    }

}

void f4()
{
    int i;
    try
    {
        if (condition) {            
            throw;
        }
        if (condition) {
            throw;
        }       
    }
    catch
    {        
        i = 0;
    }

}


int main()
{

}
