// Oniro 7.0.5 ships the Ark engine but no ark_js_vm frontend. Its platform
// libc++ ABI is __h, whereas the public NDK defaults to __n1.
#include <__config_site>
#undef _LIBCPP_ABI_NAMESPACE
#define _LIBCPP_ABI_NAMESPACE __h
#include <cstdint>
#include <string>

namespace panda {
namespace ecmascript {
class EcmaVM;
enum class ExecuteTypes : uint8_t { STATIC };

// Private platform ABI, pinned by compare.sh. In this build CreateJSVM
// zeroes 1264 bytes for the options before calling the exported constructor.
// The options live for the lifetime of this single-use benchmark process.
class JSRuntimeOptions {
    alignas(8) unsigned char opaque[1264];
public:
    JSRuntimeOptions();
    bool ParseCommand(int, const char **);
};
}
using namespace ecmascript;
class JSNApi {
public:
    static EcmaVM *CreateEcmaVM(const JSRuntimeOptions &);
    static void LoadAotFile(EcmaVM *, const std::string &);
    static bool Execute(const EcmaVM *, const std::string &, const std::string &,
                        bool, const ExecuteTypes &);
    static void DestroyJSVM(EcmaVM *);
};
}

int main(int argc, const char **argv) {
    using namespace panda;
    static JSRuntimeOptions options;
    if (argc < 2 || !options.ParseCommand(argc, argv)) return 1;
    auto *vm = JSNApi::CreateEcmaVM(options);
    if (!vm) return 2;
    for (int i = 1; i < argc - 1; ++i) {
        if (std::string(argv[i]).rfind("--aot-file=", 0) == 0) {
            JSNApi::LoadAotFile(vm, "");
            break;
        }
    }
    bool ok = JSNApi::Execute(vm, argv[argc - 1], "_GLOBAL::func_main_0", false, ExecuteTypes::STATIC);
    JSNApi::DestroyJSVM(vm);
    return ok ? 0 : 3;
}
