/* C23 6.10.2: __has_include("file") searches like #include "file" */

/* this file finds itself by name, in its own directory */
#if !__has_include("std_has_include_quoted.c")
#error "__has_include with a quoted name must find this file"
#endif

#if __has_include("no_such_file_for_has_include.h")
#error "a missing file must give 0"
#endif

/* a #pragma once header that was already included still exists */
#include "std_has_include_once.h"
#if !__has_include("std_has_include_once.h")
#error "an already included #pragma once file must give 1"
#endif
