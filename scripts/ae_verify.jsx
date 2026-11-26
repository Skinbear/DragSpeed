(function () {
    var reportFile = new File("D:/AI_Project/DragSpeed/build/ae_test_report.txt");
    reportFile.encoding = "UTF-8";
    reportFile.open("w");
    function log(msg) { reportFile.writeln(msg); }

    function pickTemplate(om) {
        var tpls = om.templates;
        log("Output module templates: " + tpls.join(" | "));
        for (var i = 0; i < tpls.length; i++) {
            if (/PNG/i.test(tpls[i])) return tpls[i];
        }
        return null;
    }

    function renderComp(comp, startSec, numFrames, outFolder, tag) {
        var rq = app.project.renderQueue;
        while (rq.numItems > 0) { rq.item(1).remove(); }
        var item = rq.items.add(comp);
        item.timeSpanStart = startSec;
        item.timeSpanDuration = numFrames * comp.frameDuration;
        var om = item.outputModule(1);
        var tpl = pickTemplate(om);
        if (tpl) { om.applyTemplate(tpl); log("[" + tag + "] Applied template: " + tpl); }
        var folder = new Folder(outFolder);
        if (!folder.exists) folder.create();
        var old = folder.getFiles();
        for (var k = 0; k < old.length; k++) { old[k].remove(); }
        om.file = new File(outFolder + "/" + tag + "_[#####].png");
        log("[" + tag + "] Rendering " + numFrames + " frames from " + startSec + "s -> " + om.file.fsName);
        try {
            rq.render();
            log("[" + tag + "] Render status=" + item.status + " (DONE=" + RQItemStatus.DONE + ")");
        } catch (e) {
            log("[" + tag + "] RENDER ERROR: " + e.toString());
        }
        var files = folder.getFiles("*.png");
        log("[" + tag + "] Output PNG files: " + files.length);
        for (var f = 0; f < files.length; f++) { log("   " + files[f].name + " bytes=" + files[f].length); }
    }

    try {
        log("=== AE 2026 DragSpeed E2E Render Verification ===");
        log("AE Version: " + app.version);
        // "DragSpeed 拖动变速设置..." built from char codes (AE 2026 menu names are UTF-8)
        log("DragSpeed settings menu command id: " + app.findMenuCommandId("DragSpeed " +
            String.fromCharCode(0x62d6, 0x52a8, 0x53d8, 0x901f, 0x8bbe, 0x7f6e) + "..."));
        app.beginSuppressDialogs();
        // Never close the current project: closing it (even with DO_NOT_SAVE_CHANGES) pops
        // "save changes?", and answering that prompt makes AE raise "{no current context}".
        // The test comp is simply created inside whatever project is open.
        if (!app.project) app.newProject();

        var footage = app.project.importFile(new ImportOptions(new File("D:/AI_Project/DragSpeed/Video/Ceshi.mp4")));
        var fps = footage.frameRate > 1 ? footage.frameRate : 30;
        var comp = app.project.items.addComp("DragSpeed_Test_Ceshi", footage.width, footage.height, footage.pixelAspect, 20, fps);
        var layer = comp.layers.add(footage);
        log("Footage: " + footage.width + "x" + footage.height + " fps=" + fps + " dur=" + footage.duration);

        // 1) Baseline (no plugin)
        renderComp(comp, 2.0, 2, "D:/AI_Project/DragSpeed/build/render_baseline", "baseline");

        // 2) DragSpeed Retimer with slow-mo fractional frames (optical flow) + fast segment (motion blur)
        var eff = layer.Effects.addProperty("ADBE DragSpeed Retimer");
        var sf = eff.property("ADBE DragSpeed Retimer-0002");
        sf.setValueAtTime(0.0, 0.0);
        sf.setValueAtTime(4.0, 30.0);   // 0.25x slow motion (fractional frames -> optical flow)
        sf.setValueAtTime(5.0, 120.0);  // 3x fast forward (motion blur)
        log("Applied DragSpeed Retimer with keyframes (0s->0f, 4s->30f, 5s->120f)");
        renderComp(comp, 2.0, 4, "D:/AI_Project/DragSpeed/build/render_slowmo", "slowmo");
        renderComp(comp, 4.4, 2, "D:/AI_Project/DragSpeed/build/render_fast", "fast");

        app.endSuppressDialogs(false);
        log("STATUS: COMPLETED_OK");
    } catch (e) {
        log("ERROR: " + e.toString() + " (line " + e.line + ")");
        try { app.endSuppressDialogs(false); } catch (_) {}
    } finally {
        reportFile.close();
    }
})();
