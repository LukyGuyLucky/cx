#ifndef MYCRT3_H
#define MYCRT3_H

#define FLAG_ON 1

#ifdef FLAG_ON
#define VAL_IFDEF 111
#define IFDEF_TAKEN 1
#else
#define VAL_IFDEF 222
#define IFDEF_TAKEN 0
#endif

#if defined(FLAG_ON) && FLAG_ON == 1
#define VAL_IF 333
#define IF_TAKEN 1
#else
#define VAL_IF 444
#define IF_TAKEN 0
#endif

#endif
