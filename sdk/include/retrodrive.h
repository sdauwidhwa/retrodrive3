/* RetroDrive WebAssembly SDK (docs/game_data.md#scripting-with-webassembly). Scripts import
   from the "retrodrive" module only, and only integers and floats cross between the game and a
   script; arrays travel through the script's own memory. Compile with any compiler targeting
   wasm32, for example the one shipped in compiler/:
   compiler/bin/clang --target=wasm32 -O2 -nostdlib -Wl,--no-entry -I sdk/include -o x.wasm x.c */
#pragma once

#define RETRODRIVE_EXPORT(name) __attribute__((export_name(#name)))
#define RETRODRIVE_IMPORT(name) __attribute__((import_module("retrodrive"), import_name(#name)))

#ifdef __cplusplus
extern "C" {
#endif

/* WebAssembly has square roots (__builtin_sqrt) but no trigonometry, exponentials or
   logarithms. These are the game's, with the same results on every machine. */
RETRODRIVE_IMPORT(sin) double retrodrive_sin(double x);
RETRODRIVE_IMPORT(cos) double retrodrive_cos(double x);
RETRODRIVE_IMPORT(asin) double retrodrive_asin(double x);
RETRODRIVE_IMPORT(acos) double retrodrive_acos(double x);
RETRODRIVE_IMPORT(atan2) double retrodrive_atan2(double y, double x);
RETRODRIVE_IMPORT(exp) double retrodrive_exp(double x);
RETRODRIVE_IMPORT(log) double retrodrive_log(double x);

/* Scripts (docs/game_data.md#scripts-built). A script is <name>.wasm in a data patch's scripts
   folder or a world's server_scripts folder. Exporting retrodrive_command makes it run when a
   player says /<name> in chat, with every other script of that name. Text is UTF-8. A call that fills a buffer copies what fits and returns the length it
   needed, so a script can call again with a larger buffer. */
#define RETRODRIVE_COMMAND RETRODRIVE_EXPORT(retrodrive_command)
/* "<public key in hex>/<profile>": the profile follows the first slash. */
RETRODRIVE_IMPORT(caller) int retrodrive_caller(char* buffer, int capacity);
/* What followed the name, without the spaces between. */
RETRODRIVE_IMPORT(arguments) int retrodrive_arguments(char* buffer, int capacity);
/* A chat line from the server, to the caller only or to every player; 1 to 512 bytes. */
RETRODRIVE_IMPORT(reply) void retrodrive_reply(const char* text, int length);
RETRODRIVE_IMPORT(broadcast) void retrodrive_broadcast(const char* text, int length);
/* Game information: each needs a permission granted in the world's
   server_scripts/permissions.json. A data patch asks for its scripts' in its own
   scripts/permissions.json, granted when a world is created with it. Without it, the call stops
   the script. */
RETRODRIVE_IMPORT(player_faction_count) int retrodrive_player_faction_count(void); /* read_factions */

#ifdef __cplusplus
}
#endif
