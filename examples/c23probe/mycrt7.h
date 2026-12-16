#ifndef MYCRT7_H
#define MYCRT7_H
#ifdef __STDC_VERSION__
#define HAS_STDCVER 1
#else
#define HAS_STDCVER 0
#endif
#if __STDC_VERSION__ == 202311L
#define VER_IS 23
#elif __STDC_VERSION__ >= 201710L
#define VER_IS 17
#elif __STDC_VERSION__ >= 201112L
#define VER_IS 11
#elif __STDC_VERSION__ >= 199901L
#define VER_IS 99
#else
#define VER_IS 0
#endif
#endif
