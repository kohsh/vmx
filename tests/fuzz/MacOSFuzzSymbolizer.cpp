#if defined(__APPLE__)
#include <unistd.h>

extern "C" const char *__asan_default_options();

extern "C" const char *__asan_default_options()
{
    static constexpr const char kLlvmSymbolizer[] = "/opt/homebrew/opt/llvm/bin/llvm-symbolizer";
    if (::access(kLlvmSymbolizer, X_OK) == 0)
    {
        return "external_symbolizer_path=/opt/homebrew/opt/llvm/bin/llvm-symbolizer";
    }
    return "symbolize=0";
}
#endif
