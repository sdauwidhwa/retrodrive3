#pragma once

#include <string_view>

// Maps a GLFW key code (the GLFW_KEY_* constants) to a human-readable name — every named key GLFW
// defines, not just the printable/layout-mapped ones glfwGetKeyName() covers (that function
// returns null for arrows, function keys, modifiers, Home/End, the keypad, etc. — exactly the
// keys most in need of a readable label). Returns an empty string_view for a code this table
// doesn't recognize (GLFW_KEY_UNKNOWN, or a value outside the current GLFW_KEY_* range), so the
// caller can fall back further (e.g. to printing the raw numeric code).
auto key_name(int key) -> std::string_view;

// Forward-declared rather than #include <GLFW/glfw3.h> here: rendered_window.hpp needs
// GLFW_INCLUDE_VULKAN defined *before* glfw3.h's first inclusion in a translation unit (to get
// glfwCreateWindowSurface etc.), and glfw3.h's own include guard would silently make a second,
// plain inclusion elsewhere in the same TU a no-op — dropping the Vulkan bits if this header
// happened to be included first. A forward declaration needs no define and never risks that
// ordering. input_events.cpp, which does need the real GLFW declarations, doesn't need Vulkan
// interop at all, so it plain-includes glfw3.h with no such constraint.
struct GLFWwindow;

// Smoke-test-grade input/window event logging: registers GLFW callbacks that log via fmt::print
// as soon as they fire, to verify the input plumbing works end to end before any real
// input-state system (key/mouse state queries, action mapping, etc.) is built on top of it. Only
// touches callback slots rendered_window doesn't already own (key, mouse button, cursor position,
// scroll, window size, window close, window focus, window iconify) — framebuffer-resize stays
// exclusively rendered_window's own callback, so installing this alongside a rendered_window never
// fights it for a slot (GLFW only allows one callback per event type per window; setting a second
// one silently replaces the first).
//
// Cursor-move logging in particular is noisy by design (fires on every mouse move) — this is a
// one-shot diagnostic smoke test, not something meant to stay wired up during normal play.
auto install_input_event_logging(GLFWwindow* window) -> void;
