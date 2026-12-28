// A server script that tells everyone how many player factions the server has when someone says
// /factions. It needs the read_factions permission.
#include <retrodrive.h>

namespace {
char g_text[64];
int  g_length;

auto append(const char* text) -> void {
    while (*text && g_length < static_cast<int>(sizeof g_text))
        g_text[g_length++] = *text++;
}
auto append_number(int value) -> void {
    char digits[12];
    int  count = 0;
    do {
        digits[count++]  = static_cast<char>('0' + value % 10);
        value           /= 10;
    } while (value > 0);
    while (count > 0 && g_length < static_cast<int>(sizeof g_text))
        g_text[g_length++] = digits[--count];
}
}

extern "C" RETRODRIVE_COMMAND void command() {
    const int count = retrodrive_player_faction_count();
    g_length        = 0;
    append("This server has ");
    append_number(count);
    append(count == 1 ? " player faction." : " player factions.");
    retrodrive_broadcast(g_text, g_length);
}
