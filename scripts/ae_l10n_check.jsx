// Localization check: how AE shows the DragSpeed effect name, category, parameter names and
// the settings menu item. Non-ASCII text is written as \uXXXX escapes so the report is readable
// regardless of encodings. Writes build/ae_l10n_report.txt, then build/l10n.flag.
(function () {
    function esc(s) {
        var out = "";
        s = String(s);
        for (var i = 0; i < s.length; i++) {
            var c = s.charCodeAt(i);
            out += (c < 128) ? s.charAt(i) : ("\\u" + ("0000" + c.toString(16)).slice(-4));
        }
        return out;
    }
    var lines = [];
    try {
        var found = false;
        for (var i = 0; i < app.effects.length; i++) {
            var e = app.effects[i];
            if (e.matchName === "ADBE DragSpeed Retimer") {
                found = true;
                lines.push("effect displayName=" + esc(e.displayName) + " category=" + esc(e.category));
            }
        }
        if (!found) lines.push("effect NOT FOUND in app.effects");

        app.beginSuppressDialogs();
        var comp = app.project.items.addComp("L10nCheck", 320, 240, 1, 2, 30);
        var solid = comp.layers.addSolid([0.2, 0.2, 0.2], "s", 320, 240, 1, 2);
        var eff = solid.Effects.addProperty("ADBE DragSpeed Retimer");
        lines.push("applied effect name=" + esc(eff.name));
        for (var p = 1; p <= eff.numProperties; p++) {
            var prop = eff.property(p);
            lines.push("param " + p + " " + prop.matchName + " name=" + esc(prop.name));
        }
        comp.remove();
        app.endSuppressDialogs(false);

        // "DragSpeed 拖动变速设置..." built from char codes (no non-ASCII in this file)
        var menuName = "DragSpeed " + String.fromCharCode(0x62d6, 0x52a8, 0x53d8, 0x901f, 0x8bbe, 0x7f6e) + "...";
        lines.push("menu id (UTF-8 name match)=" + app.findMenuCommandId(menuName));
        lines.push("menu id (old English name)=" + app.findMenuCommandId("DragSpeed Settings..."));
    } catch (err) {
        lines.push("ERROR " + err.toString() + " line " + err.line);
    }
    var f = new File("D:/AI_Project/DragSpeed/build/ae_l10n_report.txt");
    f.open("w"); f.write(lines.join("\n")); f.close();
    var flag = new File("D:/AI_Project/DragSpeed/build/l10n.flag");
    flag.open("w"); flag.write("ok"); flag.close();
})();
