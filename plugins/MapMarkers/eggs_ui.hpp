#pragma once

void DrawEggs(Context& c, const Model& model) {
    if (model.pickingChests) return;
    if (model.eggs.empty() && !model.picking) return;

    if (model.picking) {
        if (c.ui->button_enabled(c.ui->user,
                StringView(c.text.Text("action.stop_eggs", "Stop") + "##stop_eggs"),
                0, 0, true)) {
            c.eggStopRequested.store(true);
        }
        c.ui->same_line(c.ui->user, 0, 6);
        const auto index = std::to_string(std::min(model.pickIndex + 1, model.pickCount));
        const auto count = std::to_string(model.pickCount);
        const auto success = std::to_string(model.pickSuccess);
        const std::string_view arguments[]{index, count, success};
        c.ui->text(c.ui->user, StringView(c.text.Format("state.picking",
            "Picking up the eggs {0}/{1}, {2} taken", arguments)));
    } else {
        const bool canPick = std::any_of(model.eggs.begin(), model.eggs.end(),
            [](const Egg& egg) { return egg.live && egg.objectId > 0 && egg.hasPosition && !egg.complete; });
        if (c.ui->button_enabled(c.ui->user,
                StringView(c.text.Text("action.pick_eggs", "Pick up every egg") + "##pick_eggs"),
                0, 0, canPick)) {
            c.eggPickRequested.store(-1);
        }
    }

    if (model.eggs.empty()) return;
    if (!c.ui->begin_table(c.ui->user, StringView("map-markers-eggs"), 5,
            CABBIRD_UI_TABLE_V1_SIZING_STRETCH_PROP, 0, 0)) return;
    struct EndTable {
        Context& context;
        ~EndTable() { context.ui->end_table(context.ui->user); }
    } endTable{c};

    const auto cell = [&](std::string_view text) {
        c.ui->table_next_column(c.ui->user);
        if (c.ui->text_wrapped) c.ui->text_wrapped(c.ui->user, StringView(text));
        else c.ui->text(c.ui->user, StringView(text));
    };
    c.ui->table_next_row(c.ui->user);
    cell(c.text.Text("table.egg_map", "Map"));
    cell(c.text.Text("table.egg", "Kibo egg"));
    cell(c.text.Text("table.position", "World coordinates"));
    cell(c.text.Text("table.egg_state", "State"));
    cell(c.text.Text("table.action", "Action"));

    for (const auto& egg : model.eggs) {
        c.ui->table_next_row(c.ui->user);
        const auto mapName = MapName(c.text, model.mapNames, egg.sceneId);
        cell(mapName.empty() ? std::to_string(egg.sceneId) : mapName);
        cell(c.text.Text("kind.egg", "Kibo egg") + " #" + std::to_string(egg.id));
        cell(egg.hasPosition ? std::to_string(egg.position.x) + ", " +
            std::to_string(egg.position.y) + ", " + std::to_string(egg.position.z) : "-");
        if (egg.complete) cell(c.text.Text("state.egg_done", "Taken"));
        else if (egg.live) cell(c.text.Text("state.egg_live", "This refresh"));
        else cell(c.text.Text("state.egg_place", "Spawn point"));

        c.ui->table_next_column(c.ui->user);
        const auto identity = std::to_string(egg.id);
        const bool canTeleport = !model.picking && egg.id > 0 && egg.hasPosition;
        const auto pickLabel = c.text.Text("action.pick_egg", "Pick up") + "##egg_pick" + identity;
        if (c.ui->button_enabled(c.ui->user, StringView(pickLabel), 0, 0,
                canTeleport && egg.live && egg.objectId > 0 && !egg.complete)) {
            c.eggPickRequested.store(egg.id);
        }
        c.ui->same_line(c.ui->user, 0, 6);
        const auto teleportLabel = c.text.Text("action.teleport_egg", "Teleport") +
            "##egg_teleport" + identity;
        if (c.ui->button_enabled(c.ui->user, StringView(teleportLabel), 0, 0, canTeleport)) {
            c.eggTeleportRequested.store(egg.id);
        }
    }
}
