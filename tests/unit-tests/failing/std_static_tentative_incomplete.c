/* C23 6.9.3p3: a tentative definition with internal linkage shall not have an incomplete type */
static int a[]; // Error: incomplete type
