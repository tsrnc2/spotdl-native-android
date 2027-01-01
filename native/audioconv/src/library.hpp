// audioconv: an encoder library of the app, loaded at run time.
//
// The libraries stay separate, replaceable files. Only the functions used are declared, by the
// writer that uses them, so building audioconv needs none of their headers.
#pragma once

#include <dlfcn.h>

#include <string>

#include "file.hpp"

namespace audioconv {

class Library {
public:
    // `what` names it in errors ("the MP3 encoder"). Off Android the system's `host_name` is loaded,
    // which carries the version of the interface.
    Library(std::string what, [[maybe_unused]] const char* android_name, [[maybe_unused]] const char* host_name)
        : what_(std::move(what)) {
#ifdef __ANDROID__
        const char* name = android_name;
#else
        const char* name = host_name;
#endif
        // Never closed: the program runs one conversion and exits.
        handle_ = ::dlopen(name, RTLD_NOW | RTLD_LOCAL);
        if (!handle_) {
            const char* why = ::dlerror();
            throw ConvertError("cannot load " + what_ + ": " + (why ? why : name), ExitCode::NotAvailable);
        }
    }

    template <typename Function>
    void load(Function& function, const char* name) const {
        function = reinterpret_cast<Function>(::dlsym(handle_, name));
        if (!function) throw ConvertError(what_ + " has no " + name, ExitCode::NotAvailable);
    }

private:
    std::string what_;
    void* handle_ = nullptr;
};

}  // namespace audioconv
