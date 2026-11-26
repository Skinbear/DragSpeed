// Step 1 of the A->B curve check: fresh comp with Ceshi.mp4, Playhead at 2s, request a simulated
// 0.5x drag to 4s (consumed by DragSpeedHook's idle hook once this script returns).
(function () {
    app.beginSuppressDialogs();
    // Never close the current project: closing it (even with DO_NOT_SAVE_CHANGES) pops
    // "save changes?", and answering that prompt makes AE raise "{no current context}".
    // The test comp is simply created inside whatever project is open.
    if (!app.project) app.newProject();
    var footage = app.project.importFile(new ImportOptions(new File("D:/AI_Project/DragSpeed/Video/Ceshi.mp4")));
    var fps = footage.frameRate > 1 ? footage.frameRate : 30;
    var comp = app.project.items.addComp("CurveCheck", footage.width, footage.height, footage.pixelAspect, footage.duration, fps);
    var layer = comp.layers.add(footage);
    comp.openInViewer();
    layer.selected = true;
    comp.time = 2.0;
    app.endSuppressDialogs(false);

    var sim = new File(Folder.temp.fsName + "/DragSpeed_simulate_drag.txt");
    sim.open("w"); sim.write("4.0 0.5"); sim.close();
    var flag = new File("D:/AI_Project/DragSpeed/build/curve_step1.flag");
    flag.open("w"); flag.write("ok"); flag.close();
})();
