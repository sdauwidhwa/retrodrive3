#include "app.hpp"

static application singleton_instace;

auto application::instance() -> application& {
    return singleton_instace;
}