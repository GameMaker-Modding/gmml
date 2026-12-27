// TypeScript declarations for GMML JavaScript mods (QuickJS-NG ES Modules, GML snake_case style).
// Mods run as native ES Modules: use relative `import` / `export` (`./foo.js`, `./sub/bar`, `./data.json`)
// within the same mod folder, or `import("data:...")` to dynamically load user scripts/JSON from `<root>/data/<mod_id>/`;
// top-level bindings are scoped per module.

/**
 * Context passed to `gm.hook_event_pre` and `gm.hook_event_post` callbacks.
 */
interface GMEventContext {
    /** Instance ID of the `self` instance executing the event (`-1` if unavailable). */
    self: number;
    /** Instance ID of the `other` instance (e.g. colliding instance in `ev_collision`, or `-1`). */
    other: number;
    /** Object resource index owning this event handler. */
    object_index: number;
    /** Event type constant (one of `ev_*`, e.g. `ev_step`, `ev_collision`, `ev_draw`). */
    event_type: number;
    /** Sub-event number (e.g. `ev_step_normal`, target object index for `ev_collision`, or virtual key code). */
    event_number: number;
    /** Set to `true` (or return `false` in `hook_event_pre`) to skip executing the original event. */
    cancel: boolean;
}

/**
 * Context passed to `gm.hook_builtin` and `gm.hook_yyc` dynamic function hook callbacks.
 */
interface GMCallContext {
    /** Name of the hooked built-in GML function or YYC symbol. */
    name: string;
    /** Instance ID of `self` for the call (`-1` when invoked without an instance context). */
    self: number;
    /** Instance ID of `other` for the call (`-1` when unavailable). */
    other: number;
    /** Mutable arguments array passed to the function. Edits take effect if you let the original run or call `ctx.call_original()`. */
    args: any[];
    /** Set to `true` (without calling `call_original()`) to skip the original function and return your callback's return value instead. */
    cancel: boolean;
    /**
     * Invoke the original function (or next chained hook).
     * When called with no arguments, forwards the current (possibly mutated) `ctx.args`.
     * @param override_args Optional replacement arguments to pass to the original function.
     * @returns Return value of the original function (or downstream hook).
     */
    call_original(...override_args: any[]): any;
}

// ============================================================================
// Built-in GML Constants (GM8 / GMS1 / GMS2)
// ============================================================================

// Scope & math
declare const self: number;
declare const other: number;
declare const all: number;
declare const noone: number;
declare const global: number;
declare const local: number;
declare const pi: number;

// Colors (BGR 24-bit)
declare const c_aqua: number;
declare const c_black: number;
declare const c_blue: number;
declare const c_dkgray: number;
declare const c_dkgrey: number;
declare const c_fuchsia: number;
declare const c_gray: number;
declare const c_grey: number;
declare const c_green: number;
declare const c_lime: number;
declare const c_ltgray: number;
declare const c_ltgrey: number;
declare const c_maroon: number;
declare const c_navy: number;
declare const c_olive: number;
declare const c_orange: number;
declare const c_purple: number;
declare const c_red: number;
declare const c_silver: number;
declare const c_teal: number;
declare const c_white: number;
declare const c_yellow: number;

// Text alignment & file attributes
declare const fa_left: number;
declare const fa_center: number;
declare const fa_right: number;
declare const fa_top: number;
declare const fa_middle: number;
declare const fa_bottom: number;
declare const fa_readonly: number;
declare const fa_hidden: number;
declare const fa_sysfile: number;
declare const fa_volumeid: number;
declare const fa_directory: number;
declare const fa_archive: number;

// Virtual keys
declare const vk_nokey: number;
declare const vk_anykey: number;
declare const vk_backspace: number;
declare const vk_tab: number;
declare const vk_enter: number;
declare const vk_return: number;
declare const vk_shift: number;
declare const vk_control: number;
declare const vk_alt: number;
declare const vk_pause: number;
declare const vk_escape: number;
declare const vk_space: number;
declare const vk_pageup: number;
declare const vk_pagedown: number;
declare const vk_end: number;
declare const vk_home: number;
declare const vk_left: number;
declare const vk_up: number;
declare const vk_right: number;
declare const vk_down: number;
declare const vk_printscreen: number;
declare const vk_insert: number;
declare const vk_delete: number;
declare const vk_numpad0: number;
declare const vk_numpad1: number;
declare const vk_numpad2: number;
declare const vk_numpad3: number;
declare const vk_numpad4: number;
declare const vk_numpad5: number;
declare const vk_numpad6: number;
declare const vk_numpad7: number;
declare const vk_numpad8: number;
declare const vk_numpad9: number;
declare const vk_multiply: number;
declare const vk_add: number;
declare const vk_subtract: number;
declare const vk_decimal: number;
declare const vk_divide: number;
declare const vk_f1: number;
declare const vk_f2: number;
declare const vk_f3: number;
declare const vk_f4: number;
declare const vk_f5: number;
declare const vk_f6: number;
declare const vk_f7: number;
declare const vk_f8: number;
declare const vk_f9: number;
declare const vk_f10: number;
declare const vk_f11: number;
declare const vk_f12: number;
declare const vk_lshift: number;
declare const vk_rshift: number;
declare const vk_lcontrol: number;
declare const vk_rcontrol: number;
declare const vk_lalt: number;
declare const vk_ralt: number;

// Mouse buttons
declare const mb_any: number;
declare const mb_none: number;
declare const mb_left: number;
declare const mb_right: number;
declare const mb_middle: number;
declare const mb_side1: number;
declare const mb_side2: number;

// Gamepad buttons & axes
declare const gp_face1: number;
declare const gp_face2: number;
declare const gp_face3: number;
declare const gp_face4: number;
declare const gp_shoulderl: number;
declare const gp_shoulderr: number;
declare const gp_shoulderlb: number;
declare const gp_shoulderrb: number;
declare const gp_select: number;
declare const gp_start: number;
declare const gp_stickl: number;
declare const gp_stickr: number;
declare const gp_padu: number;
declare const gp_padd: number;
declare const gp_padl: number;
declare const gp_padr: number;
declare const gp_axislh: number;
declare const gp_axislv: number;
declare const gp_axisrh: number;
declare const gp_axisrv: number;

// Event types
declare const ev_create: number;
declare const ev_destroy: number;
declare const ev_alarm: number;
declare const ev_step: number;
declare const ev_collision: number;
declare const ev_keyboard: number;
declare const ev_mouse: number;
declare const ev_other: number;
declare const ev_draw: number;
declare const ev_keypress: number;
declare const ev_keyrelease: number;
declare const ev_trigger: number;
declare const ev_clean_up: number;
declare const ev_cleanup: number;
declare const ev_gesture: number;
declare const ev_pre_create: number;

// Step & draw sub-events
declare const ev_step_normal: number;
declare const ev_step_begin: number;
declare const ev_step_end: number;
declare const ev_gui: number;
declare const ev_draw_gui: number;
declare const ev_draw_resize: number;
declare const ev_draw_begin: number;
declare const ev_draw_end: number;
declare const ev_gui_begin: number;
declare const ev_gui_end: number;
declare const ev_draw_pre: number;
declare const ev_draw_post: number;

// Mouse & joystick sub-events
declare const ev_left_button: number;
declare const ev_right_button: number;
declare const ev_middle_button: number;
declare const ev_no_button: number;
declare const ev_left_press: number;
declare const ev_right_press: number;
declare const ev_middle_press: number;
declare const ev_left_release: number;
declare const ev_right_release: number;
declare const ev_middle_release: number;
declare const ev_mouse_enter: number;
declare const ev_mouse_leave: number;
declare const ev_global_press: number;
declare const ev_global_release: number;
declare const ev_joystick1_left: number;
declare const ev_joystick1_right: number;
declare const ev_joystick1_up: number;
declare const ev_joystick1_down: number;
declare const ev_joystick1_button1: number;
declare const ev_joystick1_button2: number;
declare const ev_joystick1_button3: number;
declare const ev_joystick1_button4: number;
declare const ev_joystick1_button5: number;
declare const ev_joystick1_button6: number;
declare const ev_joystick1_button7: number;
declare const ev_joystick1_button8: number;
declare const ev_joystick2_left: number;
declare const ev_joystick2_right: number;
declare const ev_joystick2_up: number;
declare const ev_joystick2_down: number;
declare const ev_joystick2_button1: number;
declare const ev_joystick2_button2: number;
declare const ev_joystick2_button3: number;
declare const ev_joystick2_button4: number;
declare const ev_joystick2_button5: number;
declare const ev_joystick2_button6: number;
declare const ev_joystick2_button7: number;
declare const ev_joystick2_button8: number;
declare const ev_global_left_button: number;
declare const ev_global_right_button: number;
declare const ev_global_middle_button: number;
declare const ev_global_left_press: number;
declare const ev_global_right_press: number;
declare const ev_global_middle_press: number;
declare const ev_global_left_release: number;
declare const ev_global_right_release: number;
declare const ev_global_middle_release: number;
declare const ev_mouse_wheel_up: number;
declare const ev_mouse_wheel_down: number;

// Other / user / async / gesture sub-events
declare const ev_outside: number;
declare const ev_boundary: number;
declare const ev_game_start: number;
declare const ev_game_end: number;
declare const ev_room_start: number;
declare const ev_room_end: number;
declare const ev_no_more_lives: number;
declare const ev_animation_end: number;
declare const ev_end_of_path: number;
declare const ev_no_more_health: number;
declare const ev_user0: number;
declare const ev_user1: number;
declare const ev_user2: number;
declare const ev_user3: number;
declare const ev_user4: number;
declare const ev_user5: number;
declare const ev_user6: number;
declare const ev_user7: number;
declare const ev_user8: number;
declare const ev_user9: number;
declare const ev_user10: number;
declare const ev_user11: number;
declare const ev_user12: number;
declare const ev_user13: number;
declare const ev_user14: number;
declare const ev_user15: number;
declare const ev_close_button: number;
declare const ev_outside_view0: number;
declare const ev_outside_view1: number;
declare const ev_outside_view2: number;
declare const ev_outside_view3: number;
declare const ev_outside_view4: number;
declare const ev_outside_view5: number;
declare const ev_outside_view6: number;
declare const ev_outside_view7: number;
declare const ev_boundary_view0: number;
declare const ev_boundary_view1: number;
declare const ev_boundary_view2: number;
declare const ev_boundary_view3: number;
declare const ev_boundary_view4: number;
declare const ev_boundary_view5: number;
declare const ev_boundary_view6: number;
declare const ev_boundary_view7: number;
declare const ev_animation_update: number;
declare const ev_animation_event: number;
declare const ev_web_image_load: number;
declare const ev_async: number;
declare const ev_web_async: number;
declare const ev_dialog: number;
declare const ev_iap: number;
declare const ev_cloud: number;
declare const ev_networking: number;
declare const ev_steam: number;
declare const ev_social: number;
declare const ev_push_notification: number;
declare const ev_save_load: number;
declare const ev_audio_recording: number;
declare const ev_audio_playback: number;
declare const ev_system_event: number;
declare const ev_gesture_tap: number;
declare const ev_gesture_double_tap: number;
declare const ev_gesture_drag_start: number;
declare const ev_gesture_dragging: number;
declare const ev_gesture_drag_end: number;
declare const ev_gesture_flick: number;
declare const ev_gesture_pinch_start: number;
declare const ev_gesture_pinch_in: number;
declare const ev_gesture_pinch_out: number;
declare const ev_gesture_pinch_end: number;
declare const ev_gesture_rotate_start: number;
declare const ev_gesture_rotating: number;
declare const ev_gesture_rotate_end: number;
declare const ev_global_gesture_tap: number;
declare const ev_global_gesture_double_tap: number;
declare const ev_global_gesture_drag_start: number;
declare const ev_global_gesture_dragging: number;
declare const ev_global_gesture_drag_end: number;
declare const ev_global_gesture_flick: number;
declare const ev_global_gesture_pinch_start: number;
declare const ev_global_gesture_pinch_in: number;
declare const ev_global_gesture_pinch_out: number;
declare const ev_global_gesture_pinch_end: number;
declare const ev_global_gesture_rotate_start: number;
declare const ev_global_gesture_rotating: number;
declare const ev_global_gesture_rotate_end: number;

// Primitives, blend modes, texture/GPU, matrices
declare const pr_pointlist: number;
declare const pr_linelist: number;
declare const pr_linestrip: number;
declare const pr_trianglelist: number;
declare const pr_trianglestrip: number;
declare const pr_trianglefan: number;
declare const bm_normal: number;
declare const bm_add: number;
declare const bm_max: number;
declare const bm_subtract: number;
declare const bm_zero: number;
declare const bm_one: number;
declare const bm_src_color: number;
declare const bm_src_colour: number;
declare const bm_inv_src_color: number;
declare const bm_inv_src_colour: number;
declare const bm_src_alpha: number;
declare const bm_inv_src_alpha: number;
declare const bm_dest_alpha: number;
declare const bm_inv_dest_alpha: number;
declare const bm_dest_color: number;
declare const bm_dest_colour: number;
declare const bm_inv_dest_color: number;
declare const bm_inv_dest_colour: number;
declare const bm_src_alpha_sat: number;
declare const tf_point: number;
declare const tf_linear: number;
declare const tf_anisotropic: number;
declare const mip_off: number;
declare const mip_on: number;
declare const mip_markedonly: number;
declare const matrix_view: number;
declare const matrix_projection: number;
declare const matrix_world: number;
declare const cmpfunc_never: number;
declare const cmpfunc_less: number;
declare const cmpfunc_equal: number;
declare const cmpfunc_lessequal: number;
declare const cmpfunc_greater: number;
declare const cmpfunc_notequal: number;
declare const cmpfunc_greaterequal: number;
declare const cmpfunc_always: number;
declare const cull_noculling: number;
declare const cull_clockwise: number;
declare const cull_counterclockwise: number;

// Paths, assets, data structures
declare const path_action_stop: number;
declare const path_action_restart: number;
declare const path_action_continue: number;
declare const path_action_reverse: number;
declare const asset_unknown: number;
declare const asset_object: number;
declare const asset_sprite: number;
declare const asset_sound: number;
declare const asset_room: number;
declare const asset_background: number;
declare const asset_path: number;
declare const asset_script: number;
declare const asset_font: number;
declare const asset_timeline: number;
declare const asset_tiles: number;
declare const asset_shader: number;
declare const asset_sequence: number;
declare const asset_animationcurve: number;
declare const asset_particlesystem: number;
declare const ds_type_map: number;
declare const ds_type_list: number;
declare const ds_type_stack: number;
declare const ds_type_queue: number;
declare const ds_type_grid: number;
declare const ds_type_priority: number;

// Cursors
declare const cr_default: number;
declare const cr_none: number;
declare const cr_arrow: number;
declare const cr_cross: number;
declare const cr_beam: number;
declare const cr_size_nesw: number;
declare const cr_size_ns: number;
declare const cr_size_nwse: number;
declare const cr_size_we: number;
declare const cr_uparrow: number;
declare const cr_hourglass: number;
declare const cr_drag: number;
declare const cr_nodrop: number;
declare const cr_hsplit: number;
declare const cr_vsplit: number;
declare const cr_multidrag: number;
declare const cr_sqlwait: number;
declare const cr_no: number;
declare const cr_appstart: number;
declare const cr_help: number;
declare const cr_handpoint: number;
declare const cr_size_all: number;

// Particles & effects
declare const pt_shape_pixel: number;
declare const pt_shape_disk: number;
declare const pt_shape_square: number;
declare const pt_shape_line: number;
declare const pt_shape_star: number;
declare const pt_shape_circle: number;
declare const pt_shape_ring: number;
declare const pt_shape_sphere: number;
declare const pt_shape_flare: number;
declare const pt_shape_spark: number;
declare const pt_shape_explosion: number;
declare const pt_shape_cloud: number;
declare const pt_shape_smoke: number;
declare const pt_shape_snow: number;
declare const ps_distr_linear: number;
declare const ps_distr_gaussian: number;
declare const ps_distr_invgaussian: number;
declare const ps_shape_rectangle: number;
declare const ps_shape_ellipse: number;
declare const ps_shape_diamond: number;
declare const ps_shape_line: number;
declare const ps_force_constant: number;
declare const ps_force_linear: number;
declare const ps_force_quadratic: number;
declare const ps_deflect_vertical: number;
declare const ps_deflect_horizontal: number;
declare const ps_change_all: number;
declare const ps_change_shape: number;
declare const ps_change_motion: number;
declare const ef_explosion: number;
declare const ef_ring: number;
declare const ef_ellipse: number;
declare const ef_firework: number;
declare const ef_smoke: number;
declare const ef_smokeup: number;
declare const ef_star: number;
declare const ef_spark: number;
declare const ef_flare: number;
declare const ef_cloud: number;
declare const ef_rain: number;
declare const ef_snow: number;

// Audio & sound effects
declare const se_none: number;
declare const se_chorus: number;
declare const se_echo: number;
declare const se_flanger: number;
declare const se_gargle: number;
declare const se_reverb: number;
declare const se_compressor: number;
declare const se_equalizer: number;
declare const audio_falloff_none: number;
declare const audio_falloff_inverse_distance: number;
declare const audio_falloff_inverse_distance_clamped: number;
declare const audio_falloff_linear_distance: number;
declare const audio_falloff_linear_distance_clamped: number;
declare const audio_falloff_exponent_distance: number;
declare const audio_falloff_exponent_distance_clamped: number;
declare const audio_old_system: number;
declare const audio_new_system: number;
declare const audio_mono: number;
declare const audio_stereo: number;
declare const audio_3d: number;

// Buffers, timezones, networking
declare const timezone_local: number;
declare const timezone_utc: number;
declare const buffer_fixed: number;
declare const buffer_grow: number;
declare const buffer_wrap: number;
declare const buffer_fast: number;
declare const buffer_vbuffer: number;
declare const buffer_network: number;
declare const buffer_u8: number;
declare const buffer_s8: number;
declare const buffer_u16: number;
declare const buffer_s16: number;
declare const buffer_u32: number;
declare const buffer_s32: number;
declare const buffer_f16: number;
declare const buffer_f32: number;
declare const buffer_f64: number;
declare const buffer_bool: number;
declare const buffer_string: number;
declare const buffer_u64: number;
declare const buffer_text: number;
declare const buffer_seek_start: number;
declare const buffer_seek_relative: number;
declare const buffer_seek_end: number;
declare const buffer_surface_copy: number;
declare const network_socket_tcp: number;
declare const network_socket_udp: number;
declare const network_socket_bluetooth: number;
declare const network_type_connect: number;
declare const network_type_disconnect: number;
declare const network_type_data: number;
declare const network_type_non_blocking_connect: number;
declare const network_config_connect_timeout: number;
declare const network_config_use_non_blocking_socket: number;
declare const network_config_enable_reliable_udp: number;
declare const network_config_disable_reliable_udp: number;

// Physics
declare const phy_joint_anchor_1_x: number;
declare const phy_joint_anchor_1_y: number;
declare const phy_joint_anchor_2_x: number;
declare const phy_joint_anchor_2_y: number;
declare const phy_joint_reaction_force_x: number;
declare const phy_joint_reaction_force_y: number;
declare const phy_joint_reaction_torque: number;
declare const phy_joint_motor_speed: number;
declare const phy_joint_angle: number;
declare const phy_joint_motor_torque: number;
declare const phy_joint_max_motor_torque: number;
declare const phy_joint_translation: number;
declare const phy_joint_speed: number;
declare const phy_joint_motor_force: number;
declare const phy_joint_max_motor_force: number;
declare const phy_joint_length_1: number;
declare const phy_joint_length_2: number;
declare const phy_joint_damping_ratio: number;
declare const phy_joint_frequency: number;
declare const phy_debug_render_shapes: number;
declare const phy_debug_render_joints: number;
declare const phy_debug_render_coms: number;
declare const phy_debug_render_aabb: number;
declare const phy_debug_render_obb: number;
declare const phy_debug_render_core_shapes: number;
declare const phy_debug_render_collision_pairs: number;

// OS, display, browser, external DLL, game speed, charsets
declare const display_landscape: number;
declare const display_portrait: number;
declare const display_landscape_flipped: number;
declare const display_portrait_flipped: number;
declare const gamespeed_fps: number;
declare const gamespeed_microseconds: number;
declare const os_unknown: number;
declare const os_win32: number;
declare const os_windows: number;
declare const os_macosx: number;
declare const os_psp: number;
declare const os_ios: number;
declare const os_android: number;
declare const os_symbian: number;
declare const os_linux: number;
declare const os_winphone: number;
declare const os_tizen: number;
declare const os_win8native: number;
declare const os_wiiu: number;
declare const os_3ds: number;
declare const os_psvita: number;
declare const os_bb10: number;
declare const os_ps4: number;
declare const os_xboxone: number;
declare const os_ps3: number;
declare const os_xbox360: number;
declare const os_uwp: number;
declare const os_amazon: number;
declare const os_tvos: number;
declare const browser_not_a_browser: number;
declare const browser_unknown: number;
declare const browser_ie: number;
declare const browser_firefox: number;
declare const browser_chrome: number;
declare const browser_safari: number;
declare const browser_safari_mobile: number;
declare const browser_opera: number;
declare const ty_real: number;
declare const ty_string: number;
declare const dll_cdecl: number;
declare const dll_stdcall: number;
declare const ANSI_CHARSET: number;
declare const DEFAULT_CHARSET: number;
declare const SYMBOL_CHARSET: number;
declare const MAC_CHARSET: number;
declare const SHIFTJIS_CHARSET: number;
declare const HANGEUL_CHARSET: number;
declare const JOHAB_CHARSET: number;
declare const GB2312_CHARSET: number;
declare const CHINESEBIG5_CHARSET: number;
declare const GREEK_CHARSET: number;
declare const TURKISH_CHARSET: number;
declare const VIETNAMESE_CHARSET: number;
declare const HEBREW_CHARSET: number;
declare const ARABIC_CHARSET: number;
declare const BALTIC_CHARSET: number;
declare const RUSSIAN_CHARSET: number;
declare const THAI_CHARSET: number;
declare const EASTEUROPE_CHARSET: number;
declare const OEM_CHARSET: number;

// ============================================================================
// Runtime APIs
// ============================================================================

/**
 * Dynamic cached proxy for invoking the attached game's native built-in GML functions directly by name.
 *
 * Functions requiring a `self` instance (such as `instance_destroy()`, `place_meeting()`, `motion_set()`,
 * `event_user()`, `draw_self()`) automatically inherit `self`/`other` inside `gm.with()` and hook callbacks.
 *
 * @example
 * gml.draw_set_font(-1);
 * gml.draw_set_color(c_white);
 * gml.draw_text(16, 14, "Hello from GMML!");
 * if (gml.keyboard_check(vk_space)) { ... }
 */
declare const gml: Record<string, (...args: any[]) => any>;

/**
 * Core GameMaker Mod Loader runtime API.
 */
declare const gm: {
    /**
     * Returns the detected GameMaker engine family
     * (e.g. `"GM8.0"`, `"GM8.1"`, `"GMS1 VM"`, `"GMS1 YYC"`, `"GMS2 VM"`, `"GMS2 YYC"`).
     */
    runtime_kind(): string;

    /**
     * Returns the attached game process architecture (`"x86"` or `"x64"`).
     */
    runtime_arch(): string;

    /**
     * Returns the executable file name of the attached game (e.g. `"Game.exe"`).
     */
    exe_name(): string;

    /**
     * Returns the number of discovered built-in GML functions callable through `gml.*` / `gm.call()`.
     */
    builtin_count(): number;

    /**
     * Returns the number of discovered compiled YYC function symbols (`0` on GM8 and VM games).
     */
    yyc_function_count(): number;

    /**
     * Returns the number of game steps (`DoAStep` iterations) executed since GMML attached.
     */
    frame_count(): number;

    /**
     * Invokes a built-in GML function by name (equivalent to `gml[builtin_name](...args)`).
     * Useful when the function name is constructed dynamically at runtime.
     *
     * @param builtin_name Exact GML built-in function name (e.g. `"draw_text"`, `"instance_create"`).
     * @param args Positional arguments converted to engine `RValue`s.
     * @returns Return value converted back to JS, or `undefined` if the function does not exist.
     */
    call(builtin_name: string, ...args: any[]): any;

    /**
     * Checks whether a native built-in GML function exists in the current game.
     *
     * @param builtin_name Exact GML built-in function name.
     * @returns `true` if callable via `gml.*` / `gm.call()`.
     */
    builtin_exists(builtin_name: string): boolean;

    /**
     * Reads a user-defined `global.<name>` variable (scalar, 1D, 2D, or GMS2.3+ multi-dimensional array element).
     * Never shadows engine built-in globals (e.g. `global.room_caption` stays separate from built-in `room_caption`).
     *
     * @param name Variable name without the `global.` prefix (e.g. `"death"`).
     * @param indices Optional array coordinates: omit for scalar/whole array, `i` for `a[i]`, `row, col` for `a[row, col]`, etc.
     * @returns Variable value, or `undefined` if not set or out of bounds.
     * @example
     * gm.variable_global_get("death");
     * gm.variable_global_get("save_grid", 1, 3);
     */
    variable_global_get(name: string, ...indices: number[]): any;

    /**
     * Writes a user-defined `global.<name>` variable.
     *
     * Supports creating and modifying arrays across GM8, GMS1, and GMS2:
     * - Assign a JS 1D/2D array directly to create/populate an array: `gm.variable_global_set("grid", [[1, 2], [3, 4]])`.
     * - Pass trailing `...indices` to write a specific element (auto-creates the array if not yet created):
     *   `gm.variable_global_set("grid", 42, 1, 3)`.
     *
     * @param name Variable name without the `global.` prefix.
     * @param value Number, boolean, string, or JS array (`1D` / `2D` / nested) to assign.
     * @param indices Optional array coordinates (`i` for 1D, `row, col` for 2D, `i, j, k` for GMS2.3+ ND).
     * @returns `true` on success.
     */
    variable_global_set(name: string, value: any, ...indices: number[]): boolean;

    /**
     * Reads an engine built-in global variable (such as `room`, `fps`, `score`, `room_caption`, `view_xview`).
     *
     * @param name Built-in global variable name.
     * @param array_index Optional array index (e.g. `0` for `view_xview[0]`); omit for scalars.
     * @returns Current value, or `undefined` if the built-in global does not exist.
     * @example
     * const room_id = gm.variable_builtin_get("room");
     * const cam_x = gm.variable_builtin_get("view_xview", 0);
     */
    variable_builtin_get(name: string, array_index?: number): any;

    /**
     * Writes a writable engine built-in global variable (such as `room_caption`, `score`, `view_xview`).
     *
     * @param name Built-in global variable name.
     * @param value New value to assign.
     * @param array_index Optional array index (e.g. `0` for `view_xview[0]`); omit for scalars.
     * @returns `true` if the variable exists, is writable, and was updated.
     */
    variable_builtin_set(name: string, value: any, array_index?: number): boolean;

    /**
     * Reads either a built-in property (`x`, `y`, `sprite_index`, `alarm`, ...) or a custom local variable on an instance.
     *
     * @param inst_id Numeric instance ID (e.g. `100001`).
     * @param name Variable name.
     * @param indices Optional array coordinates: omit for scalar/whole array, `i` for `a[i]`, `row, col` for `a[row, col]`, etc.
     * @returns Variable value, or `undefined` if the instance, variable, or index does not exist.
     * @example
     * gm.variable_instance_get(id, "alarm", 0);
     * gm.variable_instance_get(id, "grid", 2, 5);
     */
    variable_instance_get(inst_id: number, name: string, ...indices: number[]): any;

    /**
     * Writes a built-in property or custom local variable on an instance.
     *
     * Supports creating and modifying arrays across GM8, GMS1, and GMS2:
     * - Assign a JS 1D/2D array directly to create/populate an array: `gm.variable_instance_set(id, "grid", [[1, 2], [3, 4]])`.
     * - Pass trailing `...indices` to write a specific element (auto-creates the array if not yet created):
     *   `gm.variable_instance_set(id, "grid", 42, 2, 5)`.
     *
     * @param inst_id Numeric instance ID.
     * @param name Variable name.
     * @param value Number, boolean, string, or JS array (`1D` / `2D` / nested) to assign.
     * @param indices Optional array coordinates (`i` for 1D, `row, col` for 2D, `i, j, k` for GMS2.3+ ND).
     * @returns `true` on success.
     */
    variable_instance_set(inst_id: number, name: string, value: any, ...indices: number[]): boolean;

    /**
     * Enumerates the names of all user-defined custom variables currently stored on an instance.
     * Works across GM8, GMS1, and GMS2.
     *
     * @param inst_id Numeric instance ID.
     * @returns Sorted array of custom variable names (excludes built-in instance properties).
     */
    variable_instance_get_names(inst_id: number): string[];

    /**
     * Resolves any named GameMaker resource (object, sprite, sound, room, background, path, font, timeline, script, etc.)
     * to its numeric resource index.
     *
     * On GMS1/GMS2 this delegates to native `asset_get_index`; on GM8 it scans all 9 resource tables once and caches
     * results in O(1). For reverse ID-to-name lookup, call `gml.object_get_name`, `gml.room_get_name`, `gml.sprite_get_name`, etc.
     *
     * @param name Exact resource name as defined in the game project.
     * @returns Resource index (`>= 0`), or `-1` if not found.
     */
    asset_get_index(name: string): number;

    /**
     * Returns the IDs of all active instances in the current room matching an object filter.
     *
     * @param object_name_or_id Object name string (e.g. `"objPlayer"`), object index, or `all` (`-3`). Defaults to `all`.
     * @returns Array of active instance IDs (`>= 100000`).
     */
    instance_list(object_name_or_id?: string | number): number[];

    /**
     * Creates a new instance of an object at `(x, y)` across GM8, GMS1, and GMS2.
     *
     * - On GM8 / GMS1: calls `instance_create(x, y, obj)` (or `instance_create_depth` when `depth` is explicitly given on GMS1).
     * - On GMS2: automatically maps to `instance_create_depth(x, y, depth ?? 0, obj)`.
     *
     * @param x Horizontal room coordinate.
     * @param y Vertical room coordinate.
     * @param object_name_or_id Object name string (e.g. `"objBullet"`) or numeric object index.
     * @param depth Optional draw depth (defaults to the object's own depth on GM8/GMS1, or `0` on GMS2).
     * @returns Newly created instance ID (`>= 100000`), or `noone` (`-4`) on failure.
     */
    instance_create(x: number, y: number, object_name_or_id: string | number, depth?: number): number;

    /**
     * Destroys one or more instances across GM8, GMS1, and GMS2.
     *
     * Supports passing a target and optional `execute_event` flag uniformly on GM8 as well as GMS1/GMS2.
     *
     * @param target Optional instance ID (`>= 100000`), object index (`>= 0`), object name string (e.g. `"objBullet"`), `all` (`-3`), `self` (`-1`), `other` (`-2`), or `noone` (`-4`). Defaults to `self`.
     * @param execute_event Whether to run the instance's Destroy event (defaults to `true`).
     * @example
     * gm.instance_destroy(bullet_id);
     * gm.instance_destroy("objBullet", false);
     */
    instance_destroy(target?: number | string, execute_event?: boolean): void;

    /**
     * Executes `callback` with the native engine `self` context bound to one or more instances
     * (equivalent to GML's `with (target) { ... }` statement).
     *
     * Inside `callback`, all `self`-dependent GML functions (`gml.instance_destroy()`, `gml.place_meeting()`,
     * `gml.instance_change()`, `gml.motion_set()`, `gml.event_user()`, `gml.draw_self()`, etc.) operate on
     * that instance across GM8, GMS1, and GMS2. Supports nesting (`other` is set to the enclosing `self`).
     * Return `false` from `callback` to break out of multi-instance iteration early.
     *
     * @param target Instance ID (`>= 100000`), object index (`>= 0`), object name string (e.g. `"objBullet"`), `all` (`-3`), `self` (`-1`), `other` (`-2`), or `noone` (`-4`).
     * @param callback Function invoked for each matching active instance, receiving its numeric `inst_id`. Return `false` to stop early.
     * @returns Number of instances visited.
     * @example
     * // Destroy a single instance across GM8 / GMS1 / GMS2:
     * gm.with(inst_id, () => gml.instance_destroy());
     *
     * // Destroy every bullet and check collisions on the player:
     * gm.with("objBullet", () => gml.instance_destroy());
     * gm.with("objPlayer", (id) => {
     *     const x = gm.variable_instance_get(id, "x");
     *     const y = gm.variable_instance_get(id, "y");
     *     if (gml.place_meeting(x, y + 1, gm.asset_get_index("block"))) { ... }
     * });
     */
    with(target: number | string, callback: (inst_id: number) => boolean | void): number;

    /**
     * Creates a GMML dynamic Unicode font backed by an on-demand glyph atlas that works across
     * GM8.0, GM8.1, GMS1, and GMS2 without pre-baking huge codepoint ranges.
     *
     * Automatically falls back to Windows system CJK/symbol fonts for missing glyphs.
     *
     * @param name Windows system font family name (e.g. `"Microsoft YaHei"`, `"SimSun"`, `"Consolas"`),
     *             a mod-relative `.ttf` / `.otf` / `.ttc` file path (e.g. `"assets/pixel.ttf"`),
     *             or a user-data font path prefixed with `"data:"` (e.g. `"data:fonts/custom.ttf"`).
     * @param size Font height in pixels (DPI-independent, clamped to `4..256`).
     * @param bold Optional bold flag (default `false`).
     * @param italic Optional italic flag (default `false`).
     * @returns GMML font handle (`>= 1`) on success, or `-1` on failure.
     * @example
     * const f = gm.font_add("Microsoft YaHei", 16, true);
     * gm.draw_set_font(f);
     * gm.draw_text(16, 16, "死亡次数: 42");
     */
    font_add(name: string, size: number, bold?: boolean, italic?: boolean): number;

    /**
     * Releases a GMML Unicode font created by `gm.font_add()` and frees its underlying atlas sprites.
     *
     * @param font GMML font handle returned by `gm.font_add()`.
     */
    font_delete(font: number): void;

    /**
     * Checks whether a GMML Unicode font handle is currently valid.
     *
     * @param font GMML font handle.
     * @returns `true` if the handle refers to a live font created by `gm.font_add()`.
     */
    font_exists(font: number): boolean;

    /**
     * Sets the active GMML Unicode font used by `gm.draw_text()`, `gm.string_width()`, and `gm.string_height()`.
     * Pass `-1` to select the built-in default Unicode font (`Microsoft YaHei UI`, 14px).
     *
     * Separate from native `gml.draw_set_font()`; automatically saved and restored around `hook_draw_world`
     * and `hook_draw_gui` callbacks.
     *
     * @param font GMML font handle from `gm.font_add()`, or `-1` for the built-in default font.
     */
    draw_set_font(font: number): void;

    /**
     * Returns the currently active GMML Unicode font handle, or `-1` when using the built-in default font.
     */
    draw_get_font(): number;

    /**
     * Draws arbitrary UTF-8 / Unicode text (CJK, Japanese, Korean, Latin, symbols, `\n` multiline)
     * across GM8.0, GM8.1, GMS1, and GMS2 in both `hook_draw_world` and `hook_draw_gui`.
     *
     * Uses the active `gm.draw_set_font()` (or built-in default font when `-1`) and automatically inherits
     * the game's current `gml.draw_set_color()`, `gml.draw_set_alpha()`, `gml.draw_set_halign()`, and
     * `gml.draw_set_valign()` state.
     *
     * @param x Horizontal draw coordinate.
     * @param y Vertical draw coordinate.
     * @param text UTF-8 text to render (supports `\n` line breaks).
     * @example
     * gml.draw_set_color(c_yellow);
     * gml.draw_set_halign(fa_center);
     * gm.draw_text(400, 16, "当前房间: 隐藏关\n死亡次数: 12");
     */
    draw_text(x: number, y: number, text: string): void;

    /**
     * Returns the pixel width of `text` (maximum line width across `\n` lines) using the active GMML Unicode font.
     *
     * @param text UTF-8 string to measure.
     */
    string_width(text: string): number;

    /**
     * Returns the pixel height of `text` (line count times line height) using the active GMML Unicode font.
     *
     * @param text UTF-8 string to measure.
     */
    string_height(text: string): number;

    /**
     * Registers a callback invoked on the game's main thread immediately before each `DoAStep()`.
     *
     * Note on `gml.keyboard_check_pressed()`: on GM8, input pressed flags are valid here and cleared at the end
     * of `DoAStep()`; on GMS1/GMS2, input is latched at the start of `DoAStep()` and remains valid in `hook_step_post`.
     * For identical press-edge detection across all versions, compare `gml.keyboard_check()` across frames or hook `ev_step`.
     *
     * @param callback Function to run before every step.
     * @returns Hook handle that can be passed to `gm.hook_remove()`.
     */
    hook_step_pre(callback: () => void): number;

    /**
     * Registers a callback invoked on the game's main thread immediately after each `DoAStep()` completes.
     *
     * @param callback Function to run after every step.
     * @returns Hook handle that can be passed to `gm.hook_remove()`.
     */
    hook_step_post(callback: () => void): number;

    /**
     * Registers a callback invoked right after `DrawTheRoom` finishes, while the active room/view world-space
     * projection is still bound. Ideal for drawing world-space overlays such as multiplayer ghosts, hitboxes,
     * or health bars above instances.
     *
     * GMML automatically saves and restores the game's draw state (`color`, `alpha`, `font`, `halign`, `valign`)
     * around this callback.
     *
     * @param callback World-space draw callback.
     * @returns Hook handle that can be passed to `gm.hook_remove()`.
     */
    hook_draw_world(callback: () => void): number;

    /**
     * Registers a callback invoked right after `Draw_Room` finishes, in screen/GUI coordinates.
     * Ideal for drawing HUD panels, death counters, timers, or boss move indicators.
     *
     * GMML automatically saves and restores the game's draw state (`color`, `alpha`, `font`, `halign`, `valign`)
     * around this callback. Call `gml.draw_set_font(-1)` if you want consistent engine-default font rendering.
     *
     * @param callback Screen/GUI draw callback.
     * @returns Hook handle that can be passed to `gm.hook_remove()`.
     */
    hook_draw_gui(callback: () => void): number;

    /**
     * Registers a callback invoked whenever the game enters a new room (including the initial room on startup).
     *
     * @param callback Receives the numeric `room_id` of the room entered; use `gml.room_get_name(room_id)` for its name.
     * @returns Hook handle that can be passed to `gm.hook_remove()`.
     */
    hook_room_start(callback: (room_id: number) => void): number;

    /**
     * Registers a callback invoked whenever the game leaves the previous room during a room transition.
     *
     * @param callback Receives the numeric `room_id` of the room being exited.
     * @returns Hook handle that can be passed to `gm.hook_remove()`.
     */
    hook_room_end(callback: (room_id: number) => void): number;

    /**
     * Hooks an object event immediately before it executes (works across GM8, GMS1, and GMS2 VM & YYC).
     * Set `ctx.cancel = true` or return `false` to prevent the original event from running.
     *
     * @param object Object name string, numeric object index, or `all` (`-3`) for any object.
     * @param ev_type GML `ev_*` event type constant (e.g. `ev_step`, `ev_collision`, `ev_draw`), or `-1` for wildcard.
     * @param ev_number Sub-event index (e.g. `ev_step_normal`), target object name string for `ev_collision`, virtual key code, or `-1` for wildcard.
     * @param callback Handler receiving `GMEventContext`; return `false` to cancel the event.
     * @returns Hook handle that can be passed to `gm.hook_remove()`.
     */
    hook_event_pre(object: string | number, ev_type: number, ev_number: string | number, callback: (ctx: GMEventContext) => boolean | void): number;

    /**
     * Hooks an object event immediately after it finishes executing (not called if cancelled by a `hook_event_pre` handler).
     *
     * @param object Object name string, numeric object index, or `all` (`-3`) for any object.
     * @param ev_type GML `ev_*` event type constant, or `-1` for wildcard.
     * @param ev_number Sub-event index, target object name string for `ev_collision`, virtual key code, or `-1` for wildcard.
     * @param callback Handler receiving `GMEventContext`.
     * @returns Hook handle that can be passed to `gm.hook_remove()`.
     */
    hook_event_post(object: string | number, ev_type: number, ev_number: string | number, callback: (ctx: GMEventContext) => void): number;

    /**
     * Dynamically installs an inline hook on any built-in GML function by name (e.g. `"room_restart"`, `"instance_create"`).
     *
     * Multiple mods can hook the same function; hooks chain in registration order.
     * Inside the callback you can:
     * - Mutate `ctx.args` and return nothing (the original function runs automatically with updated args),
     * - Call `ctx.call_original(...)` manually and transform/return its result, or
     * - Set `ctx.cancel = true` and return a custom replacement value without calling the original.
     *
     * Note: `"string_copy"` cannot be hooked because GMML uses it internally for engine string ownership.
     *
     * @param name Exact built-in GML function name.
     * @param callback Interception handler receiving `GMCallContext`.
     * @returns Hook handle (`> 0`) on success, or `0` if the function does not exist or could not be hooked.
     */
    hook_builtin(name: string, callback: (ctx: GMCallContext) => any): number;

    /**
     * Dynamically installs an inline hook on a compiled YYC function by symbol name
     * (e.g. `"gml_Script_scrKillPlayer"`, `"gml_Object_objPlayer_Step_0"`).
     * Only available on YYC-compiled GMS1 / GMS2 games; inspect available symbols with `gm.yyc_function_list()`.
     *
     * @param name Exact YYC symbol name.
     * @param callback Interception handler receiving `GMCallContext`.
     * @returns Hook handle (`> 0`) on success, or `0` if unavailable.
     */
    hook_yyc(name: string, callback: (ctx: GMCallContext) => any): number;

    /**
     * Lists all discovered compiled YYC function symbol names in the current process.
     *
     * @returns Sorted array of YYC symbol names (empty on GM8 and VM games).
     */
    yyc_function_list(): string[];

    /**
     * Unregisters a previously registered hook (step, draw, room, event, builtin, or YYC).
     * When the last callback on a dynamic builtin or YYC hook is removed, its native detour is uninstalled.
     *
     * @param hook_id Handle returned by any `gm.hook_*()` method.
     */
    hook_remove(hook_id: number): void;
};

/**
 * Sandboxed per-mod file storage and asset bridge API.
 * Persistent user files are rooted at `<root>/data/<mod_id>/` (separate from read-only `<root>/mods/<mod_id>/`).
 * Path traversal (`..`) and absolute paths are rejected.
 */
declare const fs: {
    /**
     * Reads a UTF-8 text file relative to this mod's persistent data directory (`<root>/data/<mod_id>/`).
     *
     * @param relative_path Relative path inside `data/<mod_id>/` (e.g. `"stats.json"` or `"configs/boss.json"`).
     * @returns File contents as a string, or `null` if the file does not exist or cannot be read.
     */
    read_text(relative_path: string): string | null;

    /**
     * Writes UTF-8 text to a file relative to this mod's persistent data directory (`<root>/data/<mod_id>/`),
     * creating parent subdirectories as needed.
     *
     * @param relative_path Relative path inside `data/<mod_id>/`.
     * @param content Text content to write (overwrites existing file).
     * @returns `true` if the file was written successfully.
     */
    write_text(relative_path: string, content: string): boolean;

    /**
     * Checks whether a file or directory exists inside this mod's persistent data directory (`<root>/data/<mod_id>/`).
     *
     * @param relative_path Relative path inside `data/<mod_id>/`.
     * @returns `true` if the path exists.
     */
    exists(relative_path: string): boolean;

    /**
     * Checks whether a path inside this mod's persistent data directory (`<root>/data/<mod_id>/`) is a directory.
     *
     * @param relative_path Optional relative path inside `data/<mod_id>/`; omit or pass `""` to check the mod data root.
     * @returns `true` if the path exists and is a directory.
     */
    is_dir(relative_path?: string): boolean;

    /**
     * Lists direct entry names (files and subdirectories, sorted lexicographically) inside a directory
     * under this mod's persistent data directory (`<root>/data/<mod_id>/`).
     *
     * @param relative_path Optional relative directory path inside `data/<mod_id>/`; omit or pass `""` to list the mod data root.
     * @returns Sorted array of child names, or an empty array if the directory does not exist.
     * @example
     * for (const entry of fs.list_dir("configs")) {
     *     if (fs.is_dir(`configs/${entry}`)) { ... }
     * }
     */
    list_dir(relative_path?: string): string[];

    /**
     * Resolves a bundled asset file inside this mod's read-only folder (`<root>/mods/<mod_id>/<relative_path>`)
     * into a path that the attached GameMaker engine is guaranteed to allow reading (bypassing the GMS1/GMS2
     * filesystem sandbox cleanly via `game_save_id` without modifying the game's install folder).
     *
     * Use the returned path with `gml.sprite_add()`, `gml.sprite_replace()`, `gml.font_add()`,
     * `gml.audio_create_stream()`, `gml.background_add()`, `gml.buffer_load()`, etc.
     *
     * @param relative_path Relative path inside `mods/<mod_id>/` (e.g. `"assets/ghost.png"` or `"font.ttf"`).
     * @returns Engine-accessible file path, or `null` if the file does not exist or escapes the mod directory.
     * @example
     * const p = fs.asset_path("assets/ghost.png");
     * if (p) {
     *     const spr = gml.sprite_add(p, 4, false, false, 16, 16);
     * }
     */
    asset_path(relative_path: string): string | null;

    /**
     * Resolves a user-supplied asset file inside this mod's persistent data directory
     * (`<root>/data/<mod_id>/<relative_path>`) into an engine-accessible path, bridging the GMS1/GMS2
     * filesystem sandbox cleanly just like `fs.asset_path()`.
     *
     * Ideal for loading player-provided custom icons, sprites, fonts, or audio alongside user configs.
     *
     * @param relative_path Relative path inside `data/<mod_id>/` (e.g. `"configs/my_boss/icons/phase1.png"`).
     * @returns Engine-accessible file path, or `null` if the file does not exist or escapes `data/<mod_id>/`.
     */
    data_asset_path(relative_path: string): string | null;
};
