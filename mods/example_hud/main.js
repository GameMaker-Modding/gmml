/// <reference path="../../docs/gmml.d.ts" />

// Example GMML mod (GML snake_case style) verifying the Phase 1 closed loop across
// GM8.0, GM8.1, GMS1 (VM & YYC), and GMS2 (x86 YYC & x64 VM).

const rt_kind = gm.runtime_kind();
const rt_arch = gm.runtime_arch();
const stats_file = gm.exe_name().replace(/[^a-zA-Z0-9_.-]/g, "_") + ".json";
const hud_font = gm.font_add("Microsoft YaHei UI", 14);

let stats = { deaths: 0, room_changes: 0 };
const saved_raw = fs.read_text(stats_file);
if (saved_raw) {
    try {
        stats = Object.assign(stats, JSON.parse(saved_raw));
    } catch (e) {
        console.warn("Failed to parse saved stats:", e);
    }
}

function save_stats() {
    fs.write_text(stats_file, JSON.stringify(stats, null, 2));
}

function get_room_name(room_id) {
    if (typeof room_id !== "number" || room_id < 0) return "<none>";
    return gml.room_get_name(room_id) || ("room_" + room_id);
}

let current_room_id = gm.variable_builtin_get("room");
let current_room_name = get_room_name(current_room_id);
let player_obj = -1;
let player_was_alive = false;
let last_player_pos = null;
let last_global_death = null;

function find_player_object() {
    const candidates = ["objPlayer", "obj_player", "player", "oPlayer"];
    for (const name of candidates) {
        const idx = gm.asset_get_index(name);
        if (idx >= 0) return idx;
    }
    return -1;
}

gm.hook_room_start((room_id) => {
    current_room_id = room_id;
    current_room_name = get_room_name(room_id);
    stats.room_changes += 1;
    player_was_alive = false;
    console.log("Entered room:", current_room_name, "(id=" + room_id + ")");
});

gm.hook_step_post(() => {
    if (player_obj < 0) {
        player_obj = find_player_object();
    }

    // Track standard global.death if present in the game
    const g_death = gm.variable_global_get("death");
    if (typeof g_death === "number") {
        if (last_global_death !== null && g_death > last_global_death) {
            stats.deaths += (g_death - last_global_death);
            save_stats();
        }
        last_global_death = g_death;
    }

    if (player_obj >= 0) {
        const players = gm.instance_list(player_obj);
        if (players.length > 0) {
            const pid = players[0];
            const px = gm.variable_instance_get(pid, "x");
            const py = gm.variable_instance_get(pid, "y");
            if (typeof px === "number" && typeof py === "number") {
                last_player_pos = { x: Math.round(px), y: Math.round(py) };
            }
            player_was_alive = true;
        } else if (player_was_alive && last_global_death === null) {
            stats.deaths += 1;
            player_was_alive = false;
            save_stats();
        }
    }
});

gm.hook_draw_gui(() => {
    const c_bg = gml.make_color_rgb(10, 12, 18);
    const c_border = gml.make_color_rgb(90, 180, 255);
    const c_text = gml.make_color_rgb(240, 244, 255);

    const fps = gm.variable_builtin_get("fps") || 0;
    const line1 = `GMML [${rt_kind} ${rt_arch}] | Room: ${current_room_name} | FPS: ${Math.round(fps)}`;
    let line2 = `Deaths: ${stats.deaths} | Instances: ${gm.instance_list(all).length}`;
    if (last_player_pos) {
        line2 += ` | Player: (${last_player_pos.x}, ${last_player_pos.y})`;
    }

    // Use GMML's dynamic Unicode font renderer so HUD text looks consistent across GM8/GMS1/GMS2
    // and supports non-ASCII characters (e.g. CJK room names). GMML automatically restores the
    // game's previous draw state after this callback.
    gm.draw_set_font(hud_font);
    const line_h = Math.max(16, gm.string_height("Ag"));
    const box_w = Math.max(360, gm.string_width(line1), gm.string_width(line2)) + 20;
    const box_h = line_h * 2 + 12;

    gml.draw_set_alpha(0.72);
    gml.draw_set_color(c_bg);
    gml.draw_rectangle(8, 8, 8 + box_w, 8 + box_h, false);

    gml.draw_set_alpha(0.95);
    gml.draw_set_color(c_border);
    gml.draw_rectangle(8, 8, 8 + box_w, 8 + box_h, true);

    gml.draw_set_halign(fa_left);
    gml.draw_set_valign(fa_top);
    gml.draw_set_color(c_text);
    gm.draw_text(16, 12, line1);
    gm.draw_text(16, 12 + line_h + 2, line2);
});

console.log(`example_hud initialized on ${rt_kind} (${rt_arch}), builtins=${gm.builtin_count()}, yyc=${gm.yyc_function_count()}`);
