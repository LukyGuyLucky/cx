static_assert(sizeof(int) >= 4);
static constexpr int K = 3;
static inline int use_auto(void) { auto n = 5; return n; }
static void* nul = nullptr;
