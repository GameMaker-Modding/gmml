#pragma once

#include "core/mem_scanner.h"

#include <cstdint>

namespace gmml {

struct Gm8ResolvedAddresses {
    bool      unicode_strings = false;
    uintptr_t function_add = 0;
    uintptr_t f_variable_global_get = 0;
    uintptr_t f_variable_local_get = 0;
    uintptr_t f_variable_local_set = 0;
    uintptr_t f_screen_redraw = 0;
    uintptr_t f_room_get_name = 0;
    uintptr_t f_event_perform_object = 0;

    uintptr_t code_variable_find = 0;
    uintptr_t code_variable_find_name = 0;
    uintptr_t variable_get_value_direct = 0;
    uintptr_t variable_set_value_direct = 0;
    uintptr_t variable_get_value = 0;
    uintptr_t variable_set_value = 0;
    uintptr_t run_room_ptr_ptr = 0;
    uintptr_t room_get_instance = 0;
    uintptr_t delphi_str_clr = 0; // @UStrClr (GM81/82) or @LStrClr (GM80)

    uintptr_t draw_room = 0;
    uintptr_t draw_the_room = 0;
    uintptr_t do_a_step = 0;
    uintptr_t perform_event_object = 0;

    // Engine draw-state globals (GM8 lacks native draw_get_font/halign/valign).
    uintptr_t draw_font_addr = 0;
    uintptr_t draw_halign_addr = 0;
    uintptr_t draw_valign_addr = 0;
};

Gm8ResolvedAddresses resolve_gm8_addresses(const MemScanner& scanner, bool unicode_strings);

} // namespace gmml
