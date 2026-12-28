// A server script that greets whoever says /hello, repeating what followed. It reads no game
// information, so it needs no permission.
#include <retrodrive.h>

namespace {
char g_caller[128];
char g_arguments[256];
char g_text[512];
int  g_length;

auto append(const char* text, int length) -> void {
    for (int i = 0; i < length && g_length < static_cast<int>(sizeof g_text); ++i)
        g_text[g_length++] = text[i];
}
auto fetch(int (*source)(char*, int), char* buffer, int capacity) -> int {
    const int needed = source(buffer, capacity);
    return needed < capacity ? needed : capacity;
}
}

extern "C" RETRODRIVE_COMMAND void command() {
    const int caller  = fetch(retrodrive_caller, g_caller, sizeof g_caller);
    int       profile = 0;
    while (profile < caller && g_caller[profile] != '/')
        ++profile;
    ++profile;
    g_length = 0;
    append("Hello, ", 7);
    append(g_caller + profile, caller - profile);
    append("!", 1);
    if (const int arguments = fetch(retrodrive_arguments, g_arguments, sizeof g_arguments); arguments > 0) {
        append(" You said: ", 11);
        append(g_arguments, arguments);
    }
    retrodrive_broadcast(g_text, g_length);
}
