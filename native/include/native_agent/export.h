#pragma once
#if defined(_WIN32)
# if defined(NA_CORE_BUILD)
#  define NA_API __declspec(dllexport)
# else
#  define NA_API __declspec(dllimport)
# endif
#else
# define NA_API __attribute__((visibility("default")))
#endif
