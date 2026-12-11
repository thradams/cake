// Test 4: Enumeration constants exceeding any standard integer type

#ifdef _MSC_VER
/* MSVC: the enum is int and CONST_B and CONST_C are truncated (warning 107) */
enum HugeEnum { CONST_A = 0, CONST_B = 9223372036854775808U, CONST_C = -9223372036854775809 }; //lint 107 107
#else
enum HugeEnum {
    CONST_A = 0,
    CONST_B = 9223372036854775808U, // Error: Value exceeds any standard integer type
    CONST_C = -9223372036854775809 // Error: Value exceeds any standard integer type
};
#endif

int main() {
    return 0;
} //lint 50 127
