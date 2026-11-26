// Diagnostic: render the DragSpeed Retimer in several modes, safest first, to isolate the failing path.
(function () {
    var ROOT = "D:/AI_Project/DragSpeed/build/diag";
    var reportFile = new File("D:/AI_Project/DragSpeed/build/ae_diag_report.txt");
    reportFile.encoding = "UTF-8";
    reportFile.open("w");
    function log(msg) { reportFile.writeln(msg); }

    function pickTemplate(om) {
        var tpls = om.templates;
        for (var i = 0; i < tpls.length; i++) { if (/TIFF/i.test(tpls[i])) return tpls[i]; }
        return null;
    }

    function render(comp, startSec, numFrames, tag) {
        var rq = app.project.renderQueue;
        while (rq.numItems > 0) { rq.item(1).remove(); }
        var item = rq.items.add(comp);
        item.timeSpanStart = startSec;
        item.timeSpanDuration = numFrames * comp.frameDuration;
        var om = item.outputModule(1);
        var tpl = pickTemplate(om);
        if (tpl) om.applyTemplate(tpl);
        var folder = new Folder(ROOT + "/" + tag);
        if (!folder.exists) folder.create();
        var old = folder.getFiles();
        for (var k = 0; k < old.length; k++) { old[k].remove(); }
        om.file = new File(folder.fsName + "/" + tag + "_[#####].tif");
        var res = "OK";
        try { rq.render(); } catch (e) { res = "FAIL: " + e.toString().replace(/\s+/g, " "); }
        var n = folder.getFiles("*.tif").length;
        log("[" + tag + "] start=" + startSec + "s frames=" + numFrames + " -> " + res + " | files=" + n + " | status=" + item.status);
        return res === "OK";
    }

    try {
        log("=== DragSpeed diagnostic ===  AE " + app.version);
        app.beginSuppressDialogs();
        // Never close the current project: closing it (even with DO_NOT_SAVE_CHANGES) pops
        // "save changes?", and answering that prompt makes AE raise "{no current context}".
        // The test comp is simply created inside whatever project is open.
        if (!app.project) app.newProject();
        var footage = app.project.importFile(new ImportOptions(new File("D:/AI_Project/DragSpeed/Video/Ceshi.mp4")));
        var fps = footage.frameRate > 1 ? footage.frameRate : 30;
        var comp = app.project.items.addComp("Diag", footage.width, footage.height, footage.pixelAspect, 20, fps);
        var layer = comp.layers.add(footage);

        render(comp, 2.0, 1, "0_noeffect");

        var eff = layer.Effects.addProperty("ADBE DragSpeed Retimer");
        var p = {};
        for (var i = 1; i <= eff.numProperties; i++) {
            log("  param " + i + ": " + eff.property(i).name + " (" + eff.property(i).matchName + ")");
        }
        var en = eff.property(1), sf = eff.property(2), mode = eff.property(3), mb = eff.property(5);

        en.setValue(0);
        render(comp, 2.0, 1, "1_disabled");
        en.setValue(1);

        render(comp, 2.0, 1, "2_unset_passthrough");  // Source Frame at its default (-1) -> passthrough path
        sf.setValue(0);
        render(comp, 2.0, 1, "2b_hold_frame0");       // 0 is a real value: hold on the first frame

        sf.setValue(45);
        render(comp, 2.0, 1, "3_static_frame45");    // integer frame, single checkout at another time

        sf.setValue(45.5);
        mode.setValue(3);
        render(comp, 2.0, 1, "4_nearest_45.5");
        mode.setValue(2);
        render(comp, 2.0, 1, "5_blend_45.5");
        mode.setValue(1);
        render(comp, 2.0, 1, "6_rife_45.5");          // AI RIFE (GPU)
        mode.setValue(4);
        render(comp, 2.0, 1, "6b_dis_45.5");          // DIS optical flow (CPU)
        mode.setValue(1);

        mb.setValue(0);
        sf.setValueAtTime(0.0, 0.0);
        sf.setValueAtTime(4.0, 30.0);
        sf.setValueAtTime(5.0, 120.0);
        render(comp, 2.0, 2, "7_slowmo_keys_noblur");
        mb.setValue(65);
        render(comp, 4.4, 2, "8_fast_keys_blur");

        app.endSuppressDialogs(false);
        log("STATUS: COMPLETED_OK");
    } catch (e) {
        log("ERROR: " + e.toString() + " (line " + e.line + ")");
        try { app.endSuppressDialogs(false); } catch (_) {}
    } finally {
        reportFile.close();
    }
})();
