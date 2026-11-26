// Steps 2/3 of the A->B curve check: dump the Source Frame curve + layer out-point, then
// (on the first pass) request a second simulated drag: 2x from 10s to 11s.
(function () {
    var report = new File("D:/AI_Project/DragSpeed/build/ae_curve_report.txt");
    report.encoding = "UTF-8";
    var pass2 = report.exists;
    report.open(pass2 ? "a" : "w");
    function log(m) { report.writeln(m); }
    try {
        var comp = null;
        for (var i = 1; i <= app.project.numItems; i++) {
            if (app.project.item(i) instanceof CompItem && app.project.item(i).name === "CurveCheck") comp = app.project.item(i);
        }
        var layer = comp.layer(1);
        var eff = layer.property("ADBE Effect Parade").property("ADBE DragSpeed Retimer");
        log("===== " + (pass2 ? "AFTER 2nd drag (scrub 10s->11s at 2x)" : "AFTER 1st drag (scrub 2s->4s at 0.5x)") + " =====");
        log("expected: " + (pass2 ? "keys ...(10s,240)->(10.5s,270) 2x, after 1x, out 101.5s"
                                   : "keys (2s,60)->(6s,120) 0.5x, before/after 1x, out 102s"));
        log("layer in=" + layer.inPoint.toFixed(3) + "s out=" + layer.outPoint.toFixed(3) + "s  comp dur=" + comp.duration.toFixed(3) +
            "s  timeRemap=" + layer.timeRemapEnabled);
        if (!eff) { log("NO DragSpeed Retimer on layer!"); }
        else {
            var sf = eff.property("ADBE DragSpeed Retimer-0002");
            var names = {}; names[KeyframeInterpolationType.LINEAR] = "LIN"; names[KeyframeInterpolationType.BEZIER] = "BEZ"; names[KeyframeInterpolationType.HOLD] = "HOLD";
            log("Source Frame keys: " + sf.numKeys);
            for (var k = 1; k <= sf.numKeys; k++) {
                log("  key " + k + ": t=" + sf.keyTime(k).toFixed(3) + "s frame=" + sf.keyValue(k).toFixed(2) +
                    " in=" + names[sf.keyInInterpolationType(k)] + " out=" + names[sf.keyOutInterpolationType(k)]);
            }
            var probes = [0.5, 1.0, 1.9, 2.5, 3.5, 5.0, 8.0, 10.5, 12.0, 30.0, 60.0, 95.0];
            for (var p = 0; p < probes.length; p++) {
                var t = probes[p];
                var v0 = sf.valueAtTime(t, false), v1 = sf.valueAtTime(t + 0.1, false);
                log("  t=" + t.toFixed(2) + "s frame=" + v0.toFixed(2) + " speed=" + ((v1 - v0) / 0.1 / comp.frameRate).toFixed(3) + "x");
            }
        }
        if (!pass2) {
            layer.selected = true;
            comp.time = 10.0;
            var sim = new File(Folder.temp.fsName + "/DragSpeed_simulate_drag.txt");
            sim.open("w"); sim.write("11.0 2.0"); sim.close();
        } else {
            log("STATUS: COMPLETED_OK");
        }
    } catch (e) {
        log("ERROR: " + e.toString() + " line " + e.line);
    }
    report.close();
    var flag = new File("D:/AI_Project/DragSpeed/build/curve_step" + (pass2 ? "3" : "2") + ".flag");
    flag.open("w"); flag.write("ok"); flag.close();
})();
