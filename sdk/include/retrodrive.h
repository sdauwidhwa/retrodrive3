/* RetroDrive WebAssembly SDK (docs/game_data.md#scripting-with-webassembly). Scripts import
   from the "retrodrive" module only, and only integers and floats cross between the game and a
   script. Compile with any compiler targeting wasm32, for example the one shipped in compiler/:
   compiler/bin/clang --target=wasm32 -O2 -nostdlib -Wl,--no-entry -I sdk/include -o x.wasm x.c */
#pragma once

#define RETRODRIVE_EXPORT(name) __attribute__((export_name(#name)))
#define RETRODRIVE_IMPORT(name) __attribute__((import_module("retrodrive"), import_name(#name)))
