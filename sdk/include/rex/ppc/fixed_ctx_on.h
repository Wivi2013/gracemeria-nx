#include <rex/ppc/fixed_ctx.h>
#if defined(REX_FIXED_CTX)
#undef REX_CTX_NAME
#define REX_CTX_NAME rex_ctx_arg
#define ctx (*rex_ctx_reg)
#if defined(RENUT_FIXED_CTX_CHECK)
#undef REX_FUNC_PROLOGUE
#define REX_FUNC_PROLOGUE() REX_CTX_CHECK(REX_CTX_NAME)
#endif
#endif
